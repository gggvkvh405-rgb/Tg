#!/usr/bin/env python3
"""Deterministic tests for ws-proxy fallback route selection."""

import asyncio
import sys
import unittest
from pathlib import Path
from unittest.mock import AsyncMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'SourceFiles' / 'extera'))

from tgws.proxy import bridge
from tgws.proxy import pool as ws_pool_module


class _FakeWs:
    def __init__(self):
        self.sent = []
        self.closed = False

    async def send(self, data):
        self.sent.append(data)

    async def close(self):
        self.closed = True


class _FakeWriter:
    def __init__(self):
        self.closed = False

    def close(self):
        self.closed = True

    async def wait_closed(self):
        return None


class WsPoolDnsRouteTests(unittest.IsolatedAsyncioTestCase):
    async def test_dns_route_wins_and_cancels_blocked_configured_ip(self):
        pool = ws_pool_module._WsPool()
        dns_ws = _FakeWs()
        ip_cancelled = asyncio.Event()
        alternate_cancelled = asyncio.Event()

        async def fake_connect(host, domain, **_kwargs):
            if host in ('149.154.175.50', '149.154.174.100'):
                event = (ip_cancelled if host == '149.154.175.50'
                         else alternate_cancelled)
                try:
                    await asyncio.sleep(30)
                finally:
                    event.set()
            self.assertEqual(host, 'kws1.web.telegram.org')
            self.assertEqual(domain, 'kws1.web.telegram.org')
            return dns_ws

        with patch.object(ws_pool_module.RawWebSocket, 'connect', new=fake_connect):
            result = await pool._connect_one(
                1, '149.154.175.50', ['kws1.web.telegram.org'])

        self.assertIs(result, dns_ws)
        self.assertTrue(ip_cancelled.is_set(), 'blocked static-IP attempt should be cancelled')
        self.assertTrue(alternate_cancelled.is_set(), 'losing alternate-IP attempt should be cancelled')
        self.assertFalse(dns_ws.closed, 'winning pool connection must stay open')

    async def test_alternate_dc1_ip_wins_when_dns_and_static_routes_fail(self):
        pool = ws_pool_module._WsPool()
        alternate_ws = _FakeWs()
        started = set()

        async def fake_connect(host, domain, **_kwargs):
            started.add(host)
            if host == '149.154.174.100':
                self.assertEqual(domain, 'kws1.web.telegram.org')
                return alternate_ws
            await asyncio.sleep(30)

        with patch.object(ws_pool_module.RawWebSocket, 'connect', new=fake_connect):
            result = await pool._connect_one(
                1, '149.154.175.50', ['kws1.web.telegram.org'])

        self.assertIs(result, alternate_ws)
        self.assertIn('149.154.174.100', started)
        self.assertFalse(alternate_ws.closed, 'winning alternate-IP connection must stay open')

    async def test_custom_dc1_ip_does_not_enable_bundled_alternate(self):
        pool = ws_pool_module._WsPool()
        started = set()

        async def fail_connect(host, domain, **_kwargs):
            started.add(host)
            await asyncio.sleep(0.01)
            raise TimeoutError('blocked')

        async def fake_resolve(_domain):
            return ['203.0.113.9'], None

        with self.assertLogs(ws_pool_module.log, level='INFO') as log_capture:
            with patch.object(ws_pool_module.RawWebSocket, 'connect', new=fail_connect), \
                    patch.object(pool, '_resolve_dns_candidates', new=fake_resolve):
                result = await pool._connect_one(
                    1, '198.51.100.7', ['kws1.web.telegram.org'])

        self.assertIsNone(result)
        self.assertNotIn('149.154.174.100', started)
        route_log = '\n'.join(log_capture.output)
        self.assertIn('WS pool route failures DC1', route_log)
        self.assertIn('configured 198.51.100.7', route_log)
        self.assertIn('DNS kws1.web.telegram.org candidates=203.0.113.9', route_log)


class FallbackRaceTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.old_cf = bridge.proxy_config.fallback_cfproxy
        self.old_workers = bridge.proxy_config.cfproxy_worker_domains
        bridge.proxy_config.fallback_cfproxy = True
        bridge.proxy_config.cfproxy_worker_domains = []

    def tearDown(self):
        bridge.proxy_config.fallback_cfproxy = self.old_cf
        bridge.proxy_config.cfproxy_worker_domains = self.old_workers
        bridge.reset_tcp_backoff()

    async def _run_fallback(self, cf_connect, tcp_connect):
        with patch.object(bridge, '_connect_cfproxy', new=cf_connect), \
                patch.object(bridge, '_connect_tcp_fallback', new=tcp_connect), \
                patch.object(bridge, '_bridge_tcp_reencrypt', new=AsyncMock()), \
                patch.object(bridge, 'bridge_ws_reencrypt', new=AsyncMock()), \
                patch.object(bridge.balancer, 'update_domain_for_dc', return_value=False):
            return await bridge.do_fallback(
                reader=object(), writer=object(), relay_init=b'init', label='test',
                dc=2, is_test_dc=False, is_media=False, media_tag='',
                ctx=object())

    async def test_tcp_wins_without_waiting_for_blocked_cf(self):
        cf_cancelled = asyncio.Event()
        tcp_writer = _FakeWriter()

        async def slow_cf(*_args):
            try:
                await asyncio.sleep(30)
            finally:
                cf_cancelled.set()

        async def fast_tcp(*_args):
            await asyncio.sleep(0.01)
            return object(), tcp_writer

        self.assertTrue(await self._run_fallback(slow_cf, fast_tcp))
        self.assertTrue(cf_cancelled.is_set(), 'losing CF attempt should be cancelled')
        self.assertTrue(tcp_writer.closed, 'TCP route should close after relay ends')

    async def test_cf_wins_and_tcp_attempt_is_cancelled(self):
        tcp_cancelled = asyncio.Event()
        cf_ws = _FakeWs()

        async def fast_cf(*_args):
            await asyncio.sleep(0.01)
            return cf_ws, 'cf.example'

        async def slow_tcp(*_args):
            try:
                await asyncio.sleep(30)
            finally:
                tcp_cancelled.set()

        self.assertTrue(await self._run_fallback(fast_cf, slow_tcp))
        self.assertEqual(cf_ws.sent, [b'init'])
        self.assertTrue(cf_ws.closed, 'CF route should close after relay ends')
        self.assertTrue(tcp_cancelled.is_set(), 'losing TCP attempt should be cancelled')

    async def test_worker_pool_route_participates_in_the_race(self):
        worker_ws = _FakeWs()

        async def slow_route(*_args):
            await asyncio.sleep(30)

        with patch.object(bridge.proxy_config, 'cfproxy_worker_domains',
                          ['worker.example']), \
                patch.object(bridge.cf_worker_pool, 'get',
                             new=AsyncMock(return_value=(worker_ws, 'worker.example'))), \
                patch.object(bridge, '_connect_cfproxy', new=slow_route), \
                patch.object(bridge, '_connect_tcp_fallback', new=slow_route), \
                patch.object(bridge, '_bridge_tcp_reencrypt', new=AsyncMock()), \
                patch.object(bridge, 'bridge_ws_reencrypt', new=AsyncMock()), \
                patch.object(bridge.balancer, 'update_domain_for_dc', return_value=False):
            result = await bridge.do_fallback(
                reader=object(), writer=object(), relay_init=b'init', label='test',
                dc=2, is_test_dc=False, is_media=False, media_tag='',
                ctx=object())

        self.assertTrue(result)
        self.assertEqual(worker_ws.sent, [b'init'])
        self.assertTrue(worker_ws.closed)

    async def test_failed_cf_domains_are_cooled_and_attempts_are_bounded(self):
        original_domains = bridge.balancer.domains[:]
        original_dc_domains = dict(bridge.balancer._dc_to_domain)
        bridge.balancer.update_domains_list([
            'one.example', 'two.example', 'three.example', 'four.example',
        ])
        bridge.balancer.update_domain_for_dc(2, 'one.example')
        started = set()

        async def fail_connect(host, domain, **_kwargs):
            started.add(domain)
            await asyncio.sleep(30)

        try:
            with patch.object(bridge, 'CF_DOMAIN_CONNECT_TIMEOUT', 0.01), \
                    patch.object(bridge.RawWebSocket, 'connect', new=fail_connect):
                result = await bridge._connect_cfproxy('test', 2, False)
            self.assertIsNone(result)
            self.assertEqual(len(started), bridge.CF_MAX_PARALLEL_DOMAINS)
            self.assertTrue(all((2, domain.removeprefix('kws2.'))
                                in bridge._cf_domain_retry_after
                                for domain in started))
        finally:
            bridge.balancer.domains = original_domains
            bridge.balancer._dc_to_domain = original_dc_domains
            bridge._cf_domain_retry_after.clear()


if __name__ == '__main__':
    unittest.main(verbosity=2)
