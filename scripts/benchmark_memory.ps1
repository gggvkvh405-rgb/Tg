[CmdletBinding()]
param(
    [ValidateSet("RealSession", "Isolated")]
    [string]$Mode = "RealSession",

    [string]$ExePath = "c:\Users\mawwki\Desktop\MawGram\out\Release\MawGram.exe",

    [int]$SampleIntervalMs = 1000,
    [int]$StartupSeconds = 20,
    [int]$ActiveSeconds = 30,
    [int]$MinimizeSeconds = 20,
    [int]$TraySeconds = 45,
    [int]$RestoreSeconds = 20,

    [switch]$StopExisting,

    [string]$OutputCsv = "",
    [string]$OutputJson = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

# Win32 helper: CreateProcessW on WinSta0\Default, EnumDesktopWindows, and window control
if (-not ("MawWin32" -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

public class MawWindowInfo {
    public IntPtr Hwnd;
    public string ClassName;
    public string Title;
    public bool Visible;
    public bool Iconic;
    public IntPtr Owner;
    public int Width;
    public int Height;
}

public class MawLaunchedProcess {
    public int Pid;
    public IntPtr Handle;
}

public static class MawWin32 {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct STARTUPINFOW {
        public int cb;
        public string lpReserved;
        public string lpDesktop;
        public string lpTitle;
        public int dwX;
        public int dwY;
        public int dwXSize;
        public int dwYSize;
        public int dwXCountChars;
        public int dwYCountChars;
        public int dwFillAttribute;
        public int dwFlags;
        public short wShowWindow;
        public short cbReserved2;
        public IntPtr lpReserved2;
        public IntPtr hStdInput;
        public IntPtr hStdOutput;
        public IntPtr hStdError;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct PROCESS_INFORMATION {
        public IntPtr hProcess;
        public IntPtr hThread;
        public int dwProcessId;
        public int dwThreadId;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool CreateProcessW(
        string lpApplicationName,
        string lpCommandLine,
        IntPtr lpProcessAttributes,
        IntPtr lpThreadAttributes,
        bool bInheritHandles,
        uint dwCreationFlags,
        IntPtr lpEnvironment,
        string lpCurrentDirectory,
        ref STARTUPINFOW lpStartupInfo,
        out PROCESS_INFORMATION lpProcessInformation);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool GetExitCodeProcess(IntPtr hProcess, out int lpExitCode);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr hObject);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr OpenDesktop(string lpszDesktop, uint dwFlags, bool fInherit, uint dwDesiredAccess);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool CloseDesktop(IntPtr hDesktop);

    [DllImport("user32.dll")]
    public static extern bool EnumDesktopWindows(IntPtr hDesktop, EnumWindowsProc lpfn, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr hWnd, StringBuilder lpString, int nMaxCount);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool IsIconic(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern IntPtr GetWindow(IntPtr hWnd, uint uCmd);

    [DllImport("user32.dll")]
    public static extern bool ShowWindowAsync(IntPtr hWnd, int nCmdShow);

    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    public const int SW_HIDE = 0;
    public const int SW_MINIMIZE = 6;
    public const int SW_RESTORE = 9;
    public const uint WM_CLOSE = 0x0010;
    public const uint GW_OWNER = 4;

    public static MawLaunchedProcess LaunchOnDesktop(string exePath, string arguments, string workingDir, string desktop) {
        var si = new STARTUPINFOW();
        si.cb = Marshal.SizeOf(typeof(STARTUPINFOW));
        if (!string.IsNullOrEmpty(desktop)) {
            si.lpDesktop = desktop;
        }
        var pi = new PROCESS_INFORMATION();
        string cmdLine = "\"" + exePath + "\"" + (string.IsNullOrEmpty(arguments) ? "" : " " + arguments);
        bool ok = CreateProcessW(
            null,
            cmdLine,
            IntPtr.Zero,
            IntPtr.Zero,
            false,
            0,
            IntPtr.Zero,
            workingDir,
            ref si,
            out pi);
        if (!ok) {
            throw new Win32Exception(Marshal.GetLastWin32Error(), "CreateProcessW failed for: " + cmdLine);
        }
        CloseHandle(pi.hThread);
        return new MawLaunchedProcess { Pid = pi.dwProcessId, Handle = pi.hProcess };
    }

    public static bool WaitForProcessExit(IntPtr hProcess, int timeoutMs, out int exitCode) {
        exitCode = -1;
        if (hProcess == IntPtr.Zero) return false;
        uint wait = WaitForSingleObject(hProcess, (uint)Math.Max(0, timeoutMs));
        if (wait == 0) {
            GetExitCodeProcess(hProcess, out exitCode);
            return true;
        }
        return false;
    }

    public static void CloseProcessHandle(IntPtr hProcess) {
        if (hProcess != IntPtr.Zero) {
            CloseHandle(hProcess);
        }
    }

    private static void CollectWindow(IntPtr hWnd, int targetPid, List<MawWindowInfo> result, HashSet<long> seen) {
        long key = hWnd.ToInt64();
        if (seen.Contains(key)) return;
        uint wndPid = 0;
        GetWindowThreadProcessId(hWnd, out wndPid);
        if ((int)wndPid == targetPid) {
            seen.Add(key);
            var cls = new StringBuilder(256);
            GetClassName(hWnd, cls, cls.Capacity);
            var title = new StringBuilder(512);
            GetWindowText(hWnd, title, title.Capacity);
            RECT r;
            GetWindowRect(hWnd, out r);
            result.Add(new MawWindowInfo {
                Hwnd = hWnd,
                ClassName = cls.ToString(),
                Title = title.ToString(),
                Visible = IsWindowVisible(hWnd),
                Iconic = IsIconic(hWnd),
                Owner = GetWindow(hWnd, GW_OWNER),
                Width = Math.Max(0, r.Right - r.Left),
                Height = Math.Max(0, r.Bottom - r.Top)
            });
        }
    }

    public static List<MawWindowInfo> FindWindowsForPid(int pid) {
        var result = new List<MawWindowInfo>();
        var seen = new HashSet<long>();
        IntPtr hDesk = OpenDesktop("Default", 0, false, 0x0041);
        if (hDesk != IntPtr.Zero) {
            try {
                EnumDesktopWindows(hDesk, delegate(IntPtr hWnd, IntPtr lParam) {
                    CollectWindow(hWnd, pid, result, seen);
                    return true;
                }, IntPtr.Zero);
            } finally {
                CloseDesktop(hDesk);
            }
        }
        if (result.Count == 0) {
            EnumWindows(delegate(IntPtr hWnd, IntPtr lParam) {
                CollectWindow(hWnd, pid, result, seen);
                return true;
            }, IntPtr.Zero);
        }
        return result;
    }
}
"@
}

function Write-Utf8NoBom {
    param(
        [string]$Path,
        [string]$Content
    )
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $Content, $utf8NoBom)
}

function Start-MawGramProcess {
    param(
        [string]$Exe,
        [string[]]$ArgList,
        [string]$WorkingDir
    )
    $quoted = foreach ($a in $ArgList) {
        if ($a -match '\s') { '"' + $a + '"' } else { $a }
    }
    $argStr = $quoted -join ' '
    $launched = [MawWin32]::LaunchOnDesktop($Exe, $argStr, $WorkingDir, "WinSta0\Default")
    $procObj = [System.Diagnostics.Process]::GetProcessById($launched.Pid)
    return [PSCustomObject]@{
        Process = $procObj
        Handle  = $launched.Handle
        Pid     = $launched.Pid
    }
}

function Invoke-MawGramCommand {
    param(
        [string]$Exe,
        [string[]]$ArgList,
        [string]$WorkingDir,
        [int]$TimeoutMs = 15000
    )
    $launched = Start-MawGramProcess -Exe $Exe -ArgList $ArgList -WorkingDir $WorkingDir
    try {
        $exitCode = -1
        $done = [MawWin32]::WaitForProcessExit($launched.Handle, $TimeoutMs, [ref]$exitCode)
        if (-not $done) {
            Write-Warning "Helper command ($($ArgList -join ' ')) PID $($launched.Pid) did not exit within ${TimeoutMs}ms."
            return $null
        }
        return $exitCode
    } finally {
        [MawWin32]::CloseProcessHandle($launched.Handle)
    }
}

function Get-FileSnapshot {
    param([string]$FilePath)
    if (-not (Test-Path -LiteralPath $FilePath -PathType Leaf)) {
        return [PSCustomObject]@{
            Path             = $FilePath
            Exists           = $false
            Length           = 0
            LastWriteTimeUtc = $null
            Sha256           = $null
        }
    }
    $item = Get-Item -LiteralPath $FilePath
    $hash = (Get-FileHash -LiteralPath $FilePath -Algorithm SHA256).Hash
    return [PSCustomObject]@{
        Path             = $FilePath
        Exists           = $true
        Length           = [int64]$item.Length
        LastWriteTimeUtc = $item.LastWriteTimeUtc.ToString("o")
        Sha256           = $hash
    }
}

function Get-EnvironmentSnapshot {
    param(
        [string]$AppDir
    )
    $tdataDir = Join-Path $AppDir "tdata"
    $pluginsDir = Join-Path $tdataDir "plugins"
    $crashesDir = Join-Path $AppDir "exd_crashes"

    $pluginFiles = @()
    if (Test-Path -LiteralPath $pluginsDir -PathType Container) {
        $pluginFiles = @(Get-ChildItem -LiteralPath $pluginsDir -Recurse -File -ErrorAction SilentlyContinue)
    }
    $pluginTotalBytes = [int64]0
    foreach ($f in $pluginFiles) {
        $pluginTotalBytes += $f.Length
    }

    $crashFiles = @()
    if (Test-Path -LiteralPath $crashesDir -PathType Container) {
        $crashFiles = @(Get-ChildItem -LiteralPath $crashesDir -File -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name)
    }

    return [PSCustomObject]@{
        TimestampUtc     = (Get-Date).ToUniversalTime().ToString("o")
        KeyDatas         = Get-FileSnapshot -FilePath (Join-Path $tdataDir "key_datas")
        ExteraJson       = Get-FileSnapshot -FilePath (Join-Path $tdataDir "extera.json")
        PluginsDirExists = (Test-Path -LiteralPath $pluginsDir -PathType Container)
        PluginFileCount  = $pluginFiles.Count
        PluginTotalBytes = $pluginTotalBytes
        CrashesDirExists = (Test-Path -LiteralPath $crashesDir -PathType Container)
        CrashFiles       = $crashFiles
    }
}

function Find-BestQtWindow {
    param(
        [int]$TargetPid,
        [switch]$PreferVisible
    )
    $windows = [MawWin32]::FindWindowsForPid($TargetPid)
    $qtWindows = @($windows | Where-Object {
        $_.ClassName -like "Qt*" -and
        $_.ClassName -notlike "*Observer*" -and
        $_.ClassName -notlike "*TrayIcon*" -and
        $_.ClassName -notlike "*SaveBits*"
    })
    if ($qtWindows.Count -eq 0) {
        return $null
    }

    $candidates = $qtWindows
    if ($PreferVisible) {
        $vis = @($qtWindows | Where-Object { $_.Visible })
        if ($vis.Count -gt 0) {
            $candidates = $vis
        }
    }

    $unowned = @($candidates | Where-Object { $_.Owner -eq [IntPtr]::Zero })
    if ($unowned.Count -gt 0) {
        $candidates = $unowned
    }

    $ranked = $candidates | Sort-Object -Descending `
        @{ Expression = { if ($_.Visible) { 1 } else { 0 } } }, `
        @{ Expression = { if ($_.ClassName -like "*QWindowIcon*") { 1 } else { 0 } } }, `
        @{ Expression = { if ($_.Title -and $_.Title.Length -gt 0) { 1 } else { 0 } } }, `
        @{ Expression = { [int64]$_.Width * [int64]$_.Height } }

    return ($ranked | Select-Object -First 1)
}

function Get-PrivateWorkingSetMb {
    param([int]$TargetPid)
    try {
        $counterResult = Get-Counter -Counter '\Process(MawGram*)\ID Process', '\Process(MawGram*)\Working Set - Private' -ErrorAction Stop
        $samples = $counterResult.CounterSamples
        $idMatch = $samples | Where-Object {
            $_.Path -like '*\id process' -and [int]$_.CookedValue -eq $TargetPid
        } | Select-Object -First 1
        if ($null -eq $idMatch) {
            return $null
        }
        $pwsMatch = $samples | Where-Object {
            $_.InstanceName -eq $idMatch.InstanceName -and $_.Path -like '*\working set - private'
        } | Select-Object -First 1
        if ($null -eq $pwsMatch) {
            return $null
        }
        return [Math]::Round(($pwsMatch.CookedValue / 1MB), 2)
    } catch {
        return $null
    }
}

function Take-Sample {
    param(
        [System.Diagnostics.Process]$Process,
        [string]$Phase,
        [ref]$HwndRef,
        [datetime]$LaunchUtc
    )
    $Process.Refresh()
    if ($Process.HasExited) {
        throw "MawGram.exe (PID $($Process.Id)) exited unexpectedly during phase '$Phase' with exit code $($Process.ExitCode)."
    }

    $hwnd = $HwndRef.Value
    $needLookup = ($hwnd -eq [IntPtr]::Zero -or -not [MawWin32]::IsWindow($hwnd))
    if (-not $needLookup -and $Phase -eq "StartupSettle" -and -not [MawWin32]::IsWindowVisible($hwnd)) {
        $needLookup = $true
    }
    if ($needLookup) {
        $found = Find-BestQtWindow -TargetPid $Process.Id -PreferVisible
        if ($null -ne $found -and ($found.Visible -or $hwnd -eq [IntPtr]::Zero)) {
            $hwnd = $found.Hwnd
            $HwndRef.Value = $hwnd
        }
    }

    $visible = $false
    $iconic = $false
    if ($hwnd -ne [IntPtr]::Zero -and [MawWin32]::IsWindow($hwnd)) {
        $visible = [MawWin32]::IsWindowVisible($hwnd)
        $iconic = [MawWin32]::IsIconic($hwnd)
    }

    $pwsMb = Get-PrivateWorkingSetMb -TargetPid $Process.Id
    $nowUtc = (Get-Date).ToUniversalTime()

    return [PSCustomObject]@{
        TimestampUtc         = $nowUtc.ToString("o")
        ElapsedSeconds       = [Math]::Round(($nowUtc - $LaunchUtc).TotalSeconds, 2)
        Phase                = $Phase
        WorkingSet_MB        = [Math]::Round(($Process.WorkingSet64 / 1MB), 2)
        PrivateWorkingSet_MB = $pwsMb
        PrivateBytes_MB      = [Math]::Round(($Process.PrivateMemorySize64 / 1MB), 2)
        VirtualBytes_MB      = [Math]::Round(($Process.VirtualMemorySize64 / 1MB), 2)
        Handles              = [int]$Process.HandleCount
        Threads              = [int]$Process.Threads.Count
        HwndVisible          = $visible
        HwndIconic           = $iconic
    }
}

function Run-SamplePhase {
    param(
        [System.Diagnostics.Process]$Process,
        [string]$Phase,
        [int]$DurationSeconds,
        [int]$IntervalMs,
        [ref]$HwndRef,
        [datetime]$LaunchUtc,
        [System.Collections.Generic.List[object]]$SamplesList
    )
    $phaseStart = [System.Diagnostics.Stopwatch]::StartNew()
    $targetMs = $DurationSeconds * 1000
    while ($phaseStart.ElapsedMilliseconds -lt $targetMs) {
        $iterWatch = [System.Diagnostics.Stopwatch]::StartNew()
        $sample = Take-Sample -Process $Process -Phase $Phase -HwndRef $HwndRef -LaunchUtc $LaunchUtc
        $SamplesList.Add($sample)
        $iterWatch.Stop()
        $remainingPhaseMs = $targetMs - $phaseStart.ElapsedMilliseconds
        $sleepMs = [Math]::Min($IntervalMs - [int]$iterWatch.ElapsedMilliseconds, [int]$remainingPhaseMs)
        if ($sleepMs -gt 25) {
            Start-Sleep -Milliseconds $sleepMs
        }
    }
}

function Get-MetricStats {
    param(
        [object[]]$Values
    )
    $valid = @($Values | Where-Object { $null -ne $_ })
    if ($valid.Count -eq 0) {
        return [PSCustomObject]@{
            Min = $null
            Avg = $null
            Max = $null
            End = $null
        }
    }
    $measure = $valid | Measure-Object -Minimum -Maximum -Average
    return [PSCustomObject]@{
        Min = [Math]::Round([double]$measure.Minimum, 2)
        Avg = [Math]::Round([double]$measure.Average, 2)
        Max = [Math]::Round([double]$measure.Maximum, 2)
        End = [Math]::Round([double]$valid[$valid.Count - 1], 2)
    }
}

# ---------------- Pre-Flight Checks ----------------
if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
    throw "Executable not found: $ExePath"
}

$exeItem = Get-Item -LiteralPath $ExePath
$appDir = Split-Path -Parent $exeItem.FullName
$exeVersion = $exeItem.VersionInfo.FileVersion

Write-Host "=== MawGram Memory Benchmark ===" -ForegroundColor Cyan
Write-Host "Mode         : $Mode"
Write-Host "ExePath      : $($exeItem.FullName) (v$exeVersion, $([Math]::Round($exeItem.Length / 1MB, 2)) MB)"
Write-Host "SampleIntMs  : $SampleIntervalMs"

$existingProcs = @(Get-Process -Name "MawGram" -ErrorAction SilentlyContinue)
if ($Mode -eq "RealSession" -and $existingProcs.Count -gt 0) {
    $pidsStr = ($existingProcs | Select-Object -ExpandProperty Id) -join ", "
    if (-not $StopExisting) {
        throw "MawGram.exe is already running (PID(s): $pidsStr). Re-run with -StopExisting to cleanly close it via -quit, or use -Mode Isolated."
    }
    Write-Host "Pre-flight: Stopping existing MawGram.exe (PID(s): $pidsStr) cleanly via -quit..." -ForegroundColor Yellow
    $null = Invoke-MawGramCommand -Exe $exeItem.FullName -ArgList @("-quit") -WorkingDir $appDir -TimeoutMs 15000
    $stopWatch = [System.Diagnostics.Stopwatch]::StartNew()
    while ($stopWatch.ElapsedMilliseconds -lt 30000) {
        $stillRunning = @(Get-Process -Name "MawGram" -ErrorAction SilentlyContinue)
        if ($stillRunning.Count -eq 0) {
            break
        }
        Start-Sleep -Milliseconds 250
    }
    $remainingProcs = @(Get-Process -Name "MawGram" -ErrorAction SilentlyContinue)
    if ($remainingProcs.Count -gt 0) {
        $remPids = ($remainingProcs | Select-Object -ExpandProperty Id) -join ", "
        throw "Existing MawGram.exe (PID(s): $remPids) did not exit within 30s after -quit. Aborting safely without Stop-Process -Force."
    }
    Start-Sleep -Milliseconds 1000
    Write-Host "Pre-flight: Existing MawGram.exe exited cleanly." -ForegroundColor Green
}

$preSnapshot = Get-EnvironmentSnapshot -AppDir $appDir
Write-Host ("Pre-flight snapshot: key_datas={0} ({1} B), extera.json={2} ({3} B), plugins={4} files, exd_crashes={5} files" -f `
    $preSnapshot.KeyDatas.Exists, $preSnapshot.KeyDatas.Length, `
    $preSnapshot.ExteraJson.Exists, $preSnapshot.ExteraJson.Length, `
    $preSnapshot.PluginFileCount, $preSnapshot.CrashFiles.Count)

# ---------------- Launch Setup ----------------
$workDir = $null
$workdirArgs = @()
if ($Mode -eq "Isolated") {
    $runId = [Guid]::NewGuid().ToString("N").Substring(0, 8)
    $parentOutDir = Split-Path -Parent $appDir
    $workDir = Join-Path $parentOutDir ".bench_workdir_$runId"
    New-Item -ItemType Directory -Path $workDir -Force | Out-Null
    $workdirArgs = @("-workdir", $workDir)
    Write-Host "Isolated workdir: $workDir"
}

$launchArgs = @($workdirArgs + @("-noupdate"))
$samples = New-Object 'System.Collections.Generic.List[object]'
$proc = $null
$procHandle = [IntPtr]::Zero
$hwnd = [IntPtr]::Zero
$hwndRef = [ref]$hwnd
$launchUtc = (Get-Date).ToUniversalTime()
$cleanExitCode = $null
$cleanExitElapsedMs = $null
$benchmarkError = $null

try {
    Write-Host "Launching: $($exeItem.FullName) $($launchArgs -join ' ')" -ForegroundColor Cyan
    $launchedProc = Start-MawGramProcess -Exe $exeItem.FullName -ArgList $launchArgs -WorkingDir $appDir
    $proc = $launchedProc.Process
    $procHandle = $launchedProc.Handle
    $launchUtc = (Get-Date).ToUniversalTime()
    Write-Host "Started PID: $($proc.Id)"

    # Phase 1: StartupSettle (wait for Qt window + sample StartupSeconds)
    Write-Host "Phase 1/6: StartupSettle (${StartupSeconds}s)..." -ForegroundColor Cyan
    $waitTimer = [System.Diagnostics.Stopwatch]::StartNew()
    $cmdShowSent = $false
    while ($waitTimer.ElapsedMilliseconds -lt 15000) {
        $sample = Take-Sample -Process $proc -Phase "StartupSettle" -HwndRef $hwndRef -LaunchUtc $launchUtc
        $samples.Add($sample)
        if ($hwndRef.Value -ne [IntPtr]::Zero -and $sample.HwndVisible) {
            break
        }
        if ($waitTimer.ElapsedMilliseconds -ge 8000 -and -not $cmdShowSent) {
            $cmdShowSent = $true
            $null = Invoke-MawGramCommand -Exe $exeItem.FullName -ArgList @($workdirArgs + @("-noupdate")) -WorkingDir $appDir -TimeoutMs 10000
        }
        Start-Sleep -Milliseconds ([Math]::Min($SampleIntervalMs, 500))
    }

    $bestWnd = Find-BestQtWindow -TargetPid $proc.Id -PreferVisible
    if ($null -ne $bestWnd) {
        $hwndRef.Value = $bestWnd.Hwnd
    }
    if ($hwndRef.Value -eq [IntPtr]::Zero) {
        throw "Failed to locate any Qt* window for PID $($proc.Id) within 15s."
    }
    $wndCls = if ($bestWnd) { $bestWnd.ClassName } else { "?" }
    $wndTitle = if ($bestWnd) { $bestWnd.Title } else { "?" }
    Write-Host ("  Window HWND=0x{0:X} Class={1} Title='{2}' (Visible={3}, Iconic={4})" -f $hwndRef.Value.ToInt64(), $wndCls, $wndTitle, [MawWin32]::IsWindowVisible($hwndRef.Value), [MawWin32]::IsIconic($hwndRef.Value))

    $remainingStartup = [Math]::Max(1, $StartupSeconds - [int][Math]::Floor($waitTimer.Elapsed.TotalSeconds))
    Run-SamplePhase -Process $proc -Phase "StartupSettle" -DurationSeconds $remainingStartup -IntervalMs $SampleIntervalMs -HwndRef $hwndRef -LaunchUtc $launchUtc -SamplesList $samples

    # Phase 2: ActiveIdle
    Write-Host "Phase 2/6: ActiveIdle (${ActiveSeconds}s)..." -ForegroundColor Cyan
    if (-not [MawWin32]::IsWindowVisible($hwndRef.Value) -or [MawWin32]::IsIconic($hwndRef.Value)) {
        [MawWin32]::ShowWindowAsync($hwndRef.Value, 5) | Out-Null
        [MawWin32]::ShowWindowAsync($hwndRef.Value, [MawWin32]::SW_RESTORE) | Out-Null
        Start-Sleep -Milliseconds 500
    }
    Run-SamplePhase -Process $proc -Phase "ActiveIdle" -DurationSeconds $ActiveSeconds -IntervalMs $SampleIntervalMs -HwndRef $hwndRef -LaunchUtc $launchUtc -SamplesList $samples

    # Phase 3: MinimizeTaskbar
    Write-Host "Phase 3/6: MinimizeTaskbar (${MinimizeSeconds}s)..." -ForegroundColor Cyan
    [MawWin32]::ShowWindowAsync($hwndRef.Value, [MawWin32]::SW_MINIMIZE) | Out-Null
    Start-Sleep -Milliseconds 500
    Run-SamplePhase -Process $proc -Phase "MinimizeTaskbar" -DurationSeconds $MinimizeSeconds -IntervalMs $SampleIntervalMs -HwndRef $hwndRef -LaunchUtc $launchUtc -SamplesList $samples

    # Phase 4: TrayIdle
    Write-Host "Phase 4/6: TrayIdle (${TraySeconds}s)..." -ForegroundColor Cyan
    if ($Mode -eq "RealSession") {
        [MawWin32]::PostMessage($hwndRef.Value, [MawWin32]::WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    } else {
        [MawWin32]::ShowWindowAsync($hwndRef.Value, [MawWin32]::SW_HIDE) | Out-Null
    }
    Start-Sleep -Milliseconds 750
    Run-SamplePhase -Process $proc -Phase "TrayIdle" -DurationSeconds $TraySeconds -IntervalMs $SampleIntervalMs -HwndRef $hwndRef -LaunchUtc $launchUtc -SamplesList $samples

    # Phase 5: Restore
    Write-Host "Phase 5/6: Restore (${RestoreSeconds}s)..." -ForegroundColor Cyan
    $null = Invoke-MawGramCommand -Exe $exeItem.FullName -ArgList @($workdirArgs + @("-noupdate")) -WorkingDir $appDir -TimeoutMs 10000
    Start-Sleep -Milliseconds 1000
    $restoredWnd = Find-BestQtWindow -TargetPid $proc.Id -PreferVisible
    if ($null -ne $restoredWnd) {
        $hwndRef.Value = $restoredWnd.Hwnd
    }
    if (-not [MawWin32]::IsWindowVisible($hwndRef.Value) -or [MawWin32]::IsIconic($hwndRef.Value)) {
        [MawWin32]::ShowWindowAsync($hwndRef.Value, 5) | Out-Null
        [MawWin32]::ShowWindowAsync($hwndRef.Value, [MawWin32]::SW_RESTORE) | Out-Null
        Start-Sleep -Milliseconds 500
    }
    Write-Host ("  Restored HWND=0x{0:X} (Visible={1}, Iconic={2})" -f $hwndRef.Value.ToInt64(), [MawWin32]::IsWindowVisible($hwndRef.Value), [MawWin32]::IsIconic($hwndRef.Value))
    Run-SamplePhase -Process $proc -Phase "Restore" -DurationSeconds $RestoreSeconds -IntervalMs $SampleIntervalMs -HwndRef $hwndRef -LaunchUtc $launchUtc -SamplesList $samples

    # Phase 6: CleanExit
    Write-Host "Phase 6/6: CleanExit (-quit, waiting up to 30s)..." -ForegroundColor Cyan
    $quitWatch = [System.Diagnostics.Stopwatch]::StartNew()
    $null = Invoke-MawGramCommand -Exe $exeItem.FullName -ArgList @($workdirArgs + @("-quit")) -WorkingDir $appDir -TimeoutMs 15000
    $exitCodeVal = -1
    $exited = [MawWin32]::WaitForProcessExit($procHandle, 30000, [ref]$exitCodeVal)
    $quitWatch.Stop()
    $cleanExitElapsedMs = [int]$quitWatch.ElapsedMilliseconds

    if (-not $exited) {
        throw "MawGram.exe (PID $($proc.Id)) did not exit within 30s after -quit."
    }
    $cleanExitCode = $exitCodeVal
    Write-Host "  CleanExit completed in ${cleanExitElapsedMs}ms with ExitCode=$cleanExitCode"
    if ($cleanExitCode -ne 0) {
        throw "MawGram.exe exited with non-zero ExitCode=$cleanExitCode"
    }
} catch {
    $benchmarkError = $_.Exception.Message
    Write-Warning "Benchmark execution error: $benchmarkError"
} finally {
    if ($null -ne $proc -and -not $proc.HasExited) {
        Write-Warning "Process PID $($proc.Id) is still running after error; attempting graceful -quit..."
        try {
            $null = Invoke-MawGramCommand -Exe $exeItem.FullName -ArgList @($workdirArgs + @("-quit")) -WorkingDir $appDir -TimeoutMs 15000
            $cleanupExit = -1
            $graceful = [MawWin32]::WaitForProcessExit($procHandle, 30000, [ref]$cleanupExit)
            if (-not $graceful) {
                Write-Warning "Graceful -quit timed out after 30s for PID $($proc.Id)."
                if ($Mode -eq "Isolated") {
                    Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
                }
            }
        } catch {
            Write-Warning "Cleanup -quit failed: $($_.Exception.Message)"
        }
    }
    if ($procHandle -ne [IntPtr]::Zero) {
        [MawWin32]::CloseProcessHandle($procHandle)
    }
}

Start-Sleep -Milliseconds 500

# ---------------- Post-Flight Integrity Checks ----------------
$postSnapshot = Get-EnvironmentSnapshot -AppDir $appDir
$newCrashFiles = @($postSnapshot.CrashFiles | Where-Object { $preSnapshot.CrashFiles -notcontains $_ })
$isolatedCrashFiles = @()
if ($Mode -eq "Isolated" -and $workDir -and (Test-Path -LiteralPath (Join-Path $workDir "exd_crashes"))) {
    $isolatedCrashFiles = @(Get-ChildItem -LiteralPath (Join-Path $workDir "exd_crashes") -File -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name)
}

$exteraJsonValid = $true
if ($Mode -eq "RealSession") {
    if ($postSnapshot.ExteraJson.Exists -and $postSnapshot.ExteraJson.Length -gt 0) {
        try {
            $null = Get-Content -LiteralPath $postSnapshot.ExteraJson.Path -Raw -Encoding UTF8 | ConvertFrom-Json
        } catch {
            $exteraJsonValid = $false
        }
    } else {
        $exteraJsonValid = $false
    }
}

$keyDatasOk = $true
$pluginsCountOk = $true
if ($Mode -eq "RealSession") {
    $keyDatasOk = $postSnapshot.KeyDatas.Exists -and ($postSnapshot.KeyDatas.Length -gt 0)
    $pluginsCountOk = ($postSnapshot.PluginFileCount -eq $preSnapshot.PluginFileCount)
}
$zeroNewCrashes = ($newCrashFiles.Count -eq 0) -and ($isolatedCrashFiles.Count -eq 0)

if ($Mode -eq "Isolated" -and $workDir -and (Test-Path -LiteralPath $workDir)) {
    Remove-Item -LiteralPath $workDir -Recurse -Force -ErrorAction SilentlyContinue
}

# ---------------- Summarize Metrics ----------------
$phaseOrder = @("StartupSettle", "ActiveIdle", "MinimizeTaskbar", "TrayIdle", "Restore")
$phaseSummaries = New-Object 'System.Collections.Generic.List[object]'

foreach ($p in $phaseOrder) {
    $pSamples = @($samples | Where-Object { $_.Phase -eq $p })
    $wsStats = Get-MetricStats -Values @($pSamples | ForEach-Object { $_.WorkingSet_MB })
    $pwsStats = Get-MetricStats -Values @($pSamples | ForEach-Object { $_.PrivateWorkingSet_MB })
    $pbStats = Get-MetricStats -Values @($pSamples | ForEach-Object { $_.PrivateBytes_MB })
    $vbStats = Get-MetricStats -Values @($pSamples | ForEach-Object { $_.VirtualBytes_MB })
    $hStats = Get-MetricStats -Values @($pSamples | ForEach-Object { $_.Handles })
    $tStats = Get-MetricStats -Values @($pSamples | ForEach-Object { $_.Threads })

    $phaseSummaries.Add([PSCustomObject]@{
        Phase                = $p
        SampleCount          = $pSamples.Count
        WorkingSet_MB        = $wsStats
        PrivateWorkingSet_MB = $pwsStats
        PrivateBytes_MB      = $pbStats
        VirtualBytes_MB      = $vbStats
        Handles              = $hStats
        Threads              = $tStats
    })
}

$allWsStats = Get-MetricStats -Values @($samples | ForEach-Object { $_.WorkingSet_MB })
$allPwsStats = Get-MetricStats -Values @($samples | ForEach-Object { $_.PrivateWorkingSet_MB })
$allPbStats = Get-MetricStats -Values @($samples | ForEach-Object { $_.PrivateBytes_MB })

$traySummary = $phaseSummaries | Where-Object { $_.Phase -eq "TrayIdle" } | Select-Object -First 1
$activeSummary = $phaseSummaries | Where-Object { $_.Phase -eq "ActiveIdle" } | Select-Object -First 1

$integrityPassed = $keyDatasOk -and $exteraJsonValid -and $pluginsCountOk -and $zeroNewCrashes -and ($cleanExitCode -eq 0) -and ($null -eq $benchmarkError)

$activePwsMax = if ($activeSummary -and $null -ne $activeSummary.PrivateWorkingSet_MB.Max) { $activeSummary.PrivateWorkingSet_MB.Max } else { $null }
$trayPwsEnd = if ($traySummary -and $null -ne $traySummary.PrivateWorkingSet_MB.End) { $traySummary.PrivateWorkingSet_MB.End } else { $null }

$resultObj = [PSCustomObject]@{
    Metadata = [PSCustomObject]@{
        TimestampUtc     = (Get-Date).ToUniversalTime().ToString("o")
        Mode             = $Mode
        ExePath          = $exeItem.FullName
        ExeVersion       = $exeVersion
        ExeSizeBytes     = [int64]$exeItem.Length
        ExeLastWriteUtc  = $exeItem.LastWriteTimeUtc.ToString("o")
        SampleIntervalMs = $SampleIntervalMs
        DurationsSeconds = [PSCustomObject]@{
            StartupSettle   = $StartupSeconds
            ActiveIdle      = $ActiveSeconds
            MinimizeTaskbar = $MinimizeSeconds
            TrayIdle        = $TraySeconds
            Restore         = $RestoreSeconds
        }
        TotalSamples     = $samples.Count
    }
    Lifecycle = [PSCustomObject]@{
        CleanExitCode      = $cleanExitCode
        CleanExitElapsedMs = $cleanExitElapsedMs
        BenchmarkError     = $benchmarkError
    }
    Integrity = [PSCustomObject]@{
        Passed               = $integrityPassed
        KeyDatasOk           = $keyDatasOk
        KeyDatasSha256Pre    = $preSnapshot.KeyDatas.Sha256
        KeyDatasSha256Post   = $postSnapshot.KeyDatas.Sha256
        ExteraJsonValid      = $exteraJsonValid
        ExteraJsonSha256Pre  = $preSnapshot.ExteraJson.Sha256
        ExteraJsonSha256Post = $postSnapshot.ExteraJson.Sha256
        PluginsCountPre      = $preSnapshot.PluginFileCount
        PluginsCountPost     = $postSnapshot.PluginFileCount
        PluginsCountOk       = $pluginsCountOk
        NewCrashFiles        = $newCrashFiles
        IsolatedCrashFiles   = $isolatedCrashFiles
        ZeroNewCrashes       = $zeroNewCrashes
    }
    Overall = [PSCustomObject]@{
        WorkingSet_MB            = $allWsStats
        PrivateWorkingSet_MB     = $allPwsStats
        PrivateBytes_MB          = $allPbStats
        ActivePwsWithin400MB     = if ($null -ne $activePwsMax) { $activePwsMax -le 400.0 } else { $null }
        TrayEndPwsIn100To300MB   = if ($null -ne $trayPwsEnd) { ($trayPwsEnd -ge 100.0 -and $trayPwsEnd -le 300.0) } else { $null }
    }
    Phases  = $phaseSummaries
    Samples = $samples
}

# ---------------- Write Outputs ----------------
$inv = [System.Globalization.CultureInfo]::InvariantCulture
function Format-Inv {
    param($v)
    if ($null -eq $v) { return "" }
    return ([double]$v).ToString("0.##", $inv)
}

if ($OutputCsv) {
    $csvRows = foreach ($s in $samples) {
        [PSCustomObject]@{
            TimestampUtc         = $s.TimestampUtc
            ElapsedSeconds       = Format-Inv $s.ElapsedSeconds
            Phase                = $s.Phase
            WorkingSet_MB        = Format-Inv $s.WorkingSet_MB
            PrivateWorkingSet_MB = Format-Inv $s.PrivateWorkingSet_MB
            PrivateBytes_MB      = Format-Inv $s.PrivateBytes_MB
            VirtualBytes_MB      = Format-Inv $s.VirtualBytes_MB
            Handles              = $s.Handles
            Threads              = $s.Threads
            HwndVisible          = $s.HwndVisible
            HwndIconic           = $s.HwndIconic
        }
    }
    $csvContent = ($csvRows | ConvertTo-Csv -NoTypeInformation) -join [Environment]::NewLine
    Write-Utf8NoBom -Path $OutputCsv -Content ($csvContent + [Environment]::NewLine)
    Write-Host "CSV saved to : $OutputCsv"
}

if ($OutputJson) {
    $jsonContent = $resultObj | ConvertTo-Json -Depth 6
    Write-Utf8NoBom -Path $OutputJson -Content ($jsonContent + [Environment]::NewLine)
    Write-Host "JSON saved to: $OutputJson"
}

# ---------------- Console Summary Table ----------------
Write-Host ""
Write-Host "=== Per-Phase Summary (MB) ===" -ForegroundColor Cyan
$tableRows = foreach ($ps in $phaseSummaries) {
    [PSCustomObject]@{
        Phase                 = $ps.Phase
        N                     = $ps.SampleCount
        "WS Min/Avg/Max/End"  = "{0}/{1}/{2}/{3}" -f (Format-Inv $ps.WorkingSet_MB.Min), (Format-Inv $ps.WorkingSet_MB.Avg), (Format-Inv $ps.WorkingSet_MB.Max), (Format-Inv $ps.WorkingSet_MB.End)
        "PWS Min/Avg/Max/End" = "{0}/{1}/{2}/{3}" -f (Format-Inv $ps.PrivateWorkingSet_MB.Min), (Format-Inv $ps.PrivateWorkingSet_MB.Avg), (Format-Inv $ps.PrivateWorkingSet_MB.Max), (Format-Inv $ps.PrivateWorkingSet_MB.End)
        "PB Min/Avg/Max/End"  = "{0}/{1}/{2}/{3}" -f (Format-Inv $ps.PrivateBytes_MB.Min), (Format-Inv $ps.PrivateBytes_MB.Avg), (Format-Inv $ps.PrivateBytes_MB.Max), (Format-Inv $ps.PrivateBytes_MB.End)
        "Handles End"         = $ps.Handles.End
        "Threads End"         = $ps.Threads.End
    }
}
$tableRows | Format-Table -AutoSize | Out-String | Write-Host

Write-Host ("Integrity Passed : {0} (ExitCode={1}, NewCrashes={2}, KeyDatasOk={3}, ExteraJsonOk={4}, PluginsCount={5}->{6})" -f `
    $integrityPassed, $cleanExitCode, $newCrashFiles.Count, $keyDatasOk, $exteraJsonValid, $preSnapshot.PluginFileCount, $postSnapshot.PluginFileCount)
Write-Host ("Memory Targets   : ActivePWS_Max={0} MB (<=400: {1}), TrayPWS_End={2} MB (100-300: {3})" -f `
    (Format-Inv $activePwsMax), $resultObj.Overall.ActivePwsWithin400MB, (Format-Inv $trayPwsEnd), $resultObj.Overall.TrayEndPwsIn100To300MB)

if (-not $integrityPassed) {
    exit 1
}
exit 0
