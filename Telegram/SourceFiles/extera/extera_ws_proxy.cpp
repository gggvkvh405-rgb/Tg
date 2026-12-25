#include "extera/extera_ws_proxy.h"

#include "extera/extera_config.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "mtproto/mtproto_proxy_data.h"
#include "base/timer.h"
#include "platform/platform_specific.h"
#include "base/debug_log.h"
#include <QtCore/QDir>

#include <QtCore/QProcess>
#include <QtCore/QFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

namespace Extera::WsProxy {
namespace {

constexpr auto kDefaultPort = 1443;
constexpr auto kPortAttempts = 20;
constexpr auto kRestartDelay = crl::time(3000);
constexpr auto kMaxRestarts = 5;

struct State {
	QProcess *process = nullptr;
	MTP::ProxyData proxy;
	std::unique_ptr<base::Timer> restartTimer;
	std::unique_ptr<base::Timer> readyTimer;
	quint64 generation = 0;
	int readyAttempts = 0;
	int restarts = 0;
	bool stopping = false;
	bool probing = false;
	bool useFallbackInterpreter = false;
};

State &Instance() {
	static auto result = State();
	return result;
}

[[nodiscard]] QString PythonDir() {
#ifdef Q_OS_MAC
	const auto resources = cExeDir() + u"../Resources/python/"_q;
	if (QFile::exists(resources + u"tgws/exd_tgws.py"_q)) {
		return resources;
	}
#endif
	return cExeDir() + u"python/"_q;
}

[[nodiscard]] QString FallbackInterpreter() {
#ifdef Q_OS_WIN
	const auto bundledDir = QDir::cleanPath(PythonDir());
	for (const auto &name : { u"pythonw.exe"_q, u"python.exe"_q }) {
		const auto found = QStandardPaths::findExecutable(name);
		if (!found.isEmpty()
			&& !QDir::cleanPath(found).startsWith(bundledDir, Qt::CaseInsensitive)) {
			return found;
		}
	}
	return QString();
#else
	return QStandardPaths::findExecutable(u"python3"_q);
#endif
}

[[nodiscard]] QString Interpreter() {
#ifdef Q_OS_WIN
	const auto bundled = PythonDir() + u"pythonw.exe"_q;
	if (QFile::exists(bundled)) {
		return bundled;
	}
	return FallbackInterpreter();
#else
	for (const auto &candidate : {
			cExeDir() + u"python311/bin/python3"_q,
			PythonDir() + u"bin/python3"_q }) {
		if (QFile::exists(candidate)) {
			return candidate;
		}
	}
	const auto system = QStandardPaths::findExecutable(u"python3"_q);
	return system.isEmpty() ? (cExeDir() + u"python311/bin/python3"_q) : system;
#endif
}

[[nodiscard]] QString Script() {
	return PythonDir() + u"tgws/exd_tgws.py"_q;
}

[[nodiscard]] QString Secret() {
	auto secret = Extera::String(u"ws_proxy_secret"_q);
	if (secret.size() != 32) {
		auto bytes = QByteArray(16, Qt::Uninitialized);
		QRandomGenerator::system()->fillRange(
			reinterpret_cast<quint32*>(bytes.data()),
			bytes.size() / int(sizeof(quint32)));
		secret = QString::fromLatin1(bytes.toHex());
		Extera::Config::Instance().setString(u"ws_proxy_secret"_q, secret);
	}
	return secret;
}

[[nodiscard]] bool PortFree(int port) {
	auto server = QTcpServer();
	return server.listen(QHostAddress::LocalHost, port);
}

[[nodiscard]] int ChoosePort() {
	const auto saved = Extera::Int(u"ws_proxy_port"_q);
	const auto start = saved ? saved : kDefaultPort;
	for (auto i = 0; i != kPortAttempts; ++i) {
		if (PortFree(start + i)) {
			Extera::Config::Instance().setInt(u"ws_proxy_port"_q, start + i);
			return start + i;
		}
	}
	return start;
}

[[nodiscard]] bool IsOurs(const MTP::ProxyData &proxy) {
	return proxy.type == MTP::ProxyData::Type::Mtproto
		&& proxy.host == u"127.0.0.1"_q
		&& proxy.password.contains(Secret());
}

void DisableOurProxyIfActive() {
	if (!Core::IsAppLaunched()) {
		return;
	}
	const auto &settings = Core::App().settings().proxy();
	if (settings.isEnabled() && IsOurs(settings.selected())) {
		Core::App().setCurrentProxy(
			settings.selected(),
			MTP::ProxyData::Settings::Disabled);
	}
}

void ProbeReady(QProcess *process, int port, quint64 gen) {
	auto &state = Instance();
	if (state.stopping
		|| state.generation != gen
		|| state.process != process
		|| state.probing) {
		return;
	}
	if (++state.readyAttempts > 240) {
		if (state.readyTimer) {
			state.readyTimer->cancel();
		}
		return;
	}
	state.probing = true;
	const auto sock = new QTcpSocket(process);
	QObject::connect(sock, &QTcpSocket::connected, process, [=] {
		auto &st = Instance();
		st.probing = false;
		sock->disconnectFromHost();
		sock->deleteLater();
		if (st.stopping || st.generation != gen || st.process != process) {
			return;
		}
		if (st.readyTimer) {
			st.readyTimer->cancel();
		}
		st.restarts = 0;
		if (Core::IsAppLaunched()) {
			Core::App().setCurrentProxy(
				st.proxy,
				MTP::ProxyData::Settings::Enabled);
		}
	});
	QObject::connect(sock, &QTcpSocket::errorOccurred, process, [=](QAbstractSocket::SocketError) {
		Instance().probing = false;
		sock->deleteLater();
	});
	QTimer::singleShot(1500, sock, [sock] {
		if (sock->state() != QAbstractSocket::ConnectedState) {
			Instance().probing = false;
			sock->abort();
			sock->deleteLater();
		}
	});
	sock->connectToHost(QHostAddress::LocalHost, quint16(port));
}

void Launch();

void ScheduleRestart() {
	auto &state = Instance();
	if (state.stopping || !Enabled()) {
		return;
	} else if (state.restarts >= kMaxRestarts) {
		DisableOurProxyIfActive();
		return;
	}
	++state.restarts;
	if (!state.restartTimer) {
		state.restartTimer = std::make_unique<base::Timer>([] { Launch(); });
	}
	state.restartTimer->callOnce(kRestartDelay);
}

void Launch() {
	auto &state = Instance();
	if (state.process || !Available()) {
		return;
	}
	state.stopping = false;
	const auto port = ChoosePort();
	const auto secret = Secret();
	state.proxy = MTP::ProxyData();
	state.proxy.type = MTP::ProxyData::Type::Mtproto;
	state.proxy.host = u"127.0.0.1"_q;
	state.proxy.port = uint32(port);
	const auto fakeTls = Extera::String(u"ws_proxy_fake_tls"_q).trimmed();
	state.proxy.password = fakeTls.isEmpty()
		? (u"dd"_q + secret)
		: (u"ee"_q + secret + QString::fromLatin1(fakeTls.toUtf8().toHex()));
	auto extra = QStringList();
	const auto list = [](const QString &key) {
		return Extera::String(key).split(
			QRegularExpression(u"[\\s,;]+"_q),
			Qt::SkipEmptyParts);
	};
	for (const auto &dc : list(u"ws_proxy_dc_ip"_q)) {
		extra << u"--dc-ip"_q << dc;
	}
	extra << u"--buf-kb"_q
		<< QString::number(std::clamp(
			Extera::Int(u"ws_proxy_buf_kb"_q),
			4,
			65536));
	extra << u"--pool-size"_q
		<< QString::number(std::clamp(
			Extera::Int(u"ws_proxy_pool"_q),
			0,
			64));
	if (!Extera::Bool(u"ws_proxy_cf"_q)) {
		extra << u"--no-cfproxy"_q;
	}
	for (const auto &domain : list(u"ws_proxy_cf_domain"_q)) {
		extra << u"--cfproxy-domain"_q << domain;
	}
	for (const auto &domain : list(u"ws_proxy_cf_worker"_q)) {
		extra << u"--cfproxy-worker-domain"_q << domain;
	}
	if (!Extera::Bool(u"ws_proxy_h2"_q)) {
		extra << u"--no-h2"_q;
	}
	if (!Extera::Bool(u"ws_proxy_secure"_q)) {
		extra << u"--no-secure"_q;
	}
	if (!fakeTls.isEmpty()) {
		extra << u"--fake-tls-domain"_q << fakeTls;
	}
	if (Extera::Bool(u"ws_proxy_log"_q)) {
		extra << u"--log-file"_q << (cWorkingDir() + u"tdata/tgws.log"_q);
	}

	const auto process = new QProcess(qApp);
	state.process = process;
	process->setWorkingDirectory(PythonDir());
	auto program = Interpreter();
	if (state.useFallbackInterpreter) {
		if (const auto fb = FallbackInterpreter(); !fb.isEmpty()) {
			program = fb;
		}
	}
	auto environment = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_WIN
	environment.insert(u"EXD_TGWS_LIB"_q, PythonDir() + u"Lib/site-packages"_q);
	if (!state.useFallbackInterpreter) {
		const auto pyDir = QDir::toNativeSeparators(PythonDir());
		const auto dllDir = QDir::toNativeSeparators(PythonDir() + u"DLLs"_q);
		const auto oldPath = environment.value(u"PATH"_q);
		environment.insert(u"PATH"_q, dllDir + u";"_q + pyDir + u";"_q + oldPath);
	}
#else
	environment.insert(u"EXD_TGWS_LIB"_q, psAppDataPath() + u"tgws-lib"_q);
#endif
	process->setProcessEnvironment(environment);
	process->setProgram(program);
	process->setArguments(QStringList{
		u"-I"_q,
		Script(),
		QString::number(QCoreApplication::applicationPid()),
		u"--port"_q,
		QString::number(port),
		u"--secret"_q,
		secret,
	} + extra);
	process->setStandardOutputFile(QProcess::nullDevice());
	const auto gen = ++state.generation;
	state.readyAttempts = 0;
	state.probing = false;
	// Always capture the interpreter's stderr: it is the proxy's log
	// (INFO/WARN/tracebacks) and the only way to diagnose user machines.
	const auto errLog = cWorkingDir() + u"tdata/tgws.err.log"_q;
	QDir().mkpath(cWorkingDir() + u"tdata"_q);
	{
		QFile file(errLog);
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.close();
		}
	}
	process->setStandardErrorFile(errLog, QIODevice::Append);
	QObject::connect(process, &QProcess::started, [=] {
		auto &st = Instance();
		if (st.stopping || st.generation != gen || st.process != process) {
			return;
		}
		st.readyTimer = std::make_unique<base::Timer>([=] {
			ProbeReady(process, port, gen);
		});
		st.readyTimer->callEach(50);
		ProbeReady(process, port, gen);
	});
	QObject::connect(
		process,
		&QProcess::finished,
		[=](int exitCode, QProcess::ExitStatus) {
			const auto errText = QString::fromUtf8(process->readAllStandardError()).trimmed();
			if (!errText.isEmpty() || exitCode != 0) {
				LOG(("WsProxy: process exited (%1), log: %2 %3")
					.arg(exitCode)
					.arg(errLog)
					.arg(errText.left(500)));
			}
			auto &state = Instance();
			if (state.process == process) {
				++state.generation;
				state.probing = false;
				if (state.readyTimer) {
					state.readyTimer->cancel();
				}
				state.process = nullptr;
				process->deleteLater();
				DisableOurProxyIfActive();
				if (exitCode != 0
					&& !state.useFallbackInterpreter
					&& !FallbackInterpreter().isEmpty()) {
					state.useFallbackInterpreter = true;
					LOG(("WsProxy: switching to fallback Python interpreter"));
				}
				ScheduleRestart();
			}
		});
	QObject::connect(
		process,
		&QProcess::errorOccurred,
		[=](QProcess::ProcessError error) {
			if (error != QProcess::FailedToStart) {
				return;
			}
			auto &state = Instance();
			if (state.process == process) {
				++state.generation;
				state.probing = false;
				if (state.readyTimer) {
					state.readyTimer->cancel();
				}
				state.process = nullptr;
				process->deleteLater();
				DisableOurProxyIfActive();
			}
		});
	process->start();
}

} // namespace

void Stop() {
	auto &state = Instance();
	state.stopping = true;
	++state.generation;
	state.probing = false;
	if (state.readyTimer) {
		state.readyTimer->cancel();
	}
	if (state.restartTimer) {
		state.restartTimer->cancel();
	}
	if (const auto process = base::take(state.process)) {
		process->disconnect();
		process->kill();
		process->waitForFinished(1000);
		process->deleteLater();
	}
	DisableOurProxyIfActive();
}

bool Available() {
	return QFile::exists(Interpreter()) && QFile::exists(Script());
}

bool Enabled() {
	return Available() && Extera::Bool(u"ws_proxy"_q);
}

void Start() {
	static auto quitHooked = false;
	if (!quitHooked && QCoreApplication::instance()) {
		quitHooked = true;
		QObject::connect(
			QCoreApplication::instance(),
			&QCoreApplication::aboutToQuit,
			[] { Stop(); });
	}
	if (Enabled()) {
		Instance().restarts = 0;
		Instance().useFallbackInterpreter = false;
		Launch();
	}
}

void Restart() {
	if (Enabled()) {
		Stop();
		Instance().restarts = 0;
		Launch();
	}
}

void SetEnabled(bool enabled) {
	Extera::Config::Instance().setBool(u"ws_proxy"_q, enabled);
	if (enabled) {
		Start();
	} else {
		Stop();
	}
}

} // namespace Extera::WsProxy
