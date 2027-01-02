# Drags files from a form onto evi_smoke.exe with the real mouse, so it needs
# an unlocked desktop that nobody is using:
#   powershell -Sta -File drag_test.ps1 path\to\evi_smoke.exe
param([Parameter(Mandatory)][string]$Smoke)
$ErrorActionPreference = 'Stop'

Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System;
using System.Collections.Specialized;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

public static class Drag
{
  [StructLayout(LayoutKind.Sequential)]
  public struct Rect { public int Left, Top, Right, Bottom; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern bool GetCursorPos(out Point at);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point at);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern void mouse_event(uint what, int x, int y, uint data, UIntPtr extra);
  [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
  [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr window, ref Point at);

  static readonly IntPtr TopMost = new IntPtr(-1);

  // Drags onto each part of the window's width, and says what came of it.
  public static string[] Run(IntPtr window, string[] files, double[] parts)
  {
    var results = new string[parts.Length];
    Exception failed = null;
    Point before;
    GetCursorPos(out before);
    SetWindowPos(window, TopMost, 520, 10, 480, 500, 0x10);
    var form = new Form {
      StartPosition = FormStartPosition.Manual,
      Bounds = new Rectangle(10, 10, 480, 500),
      TopMost = true,
    };
    int at = 0;
    form.MouseDown += (sender, e) => {
      var paths = new StringCollection();
      paths.AddRange(files);
      var data = new DataObject();
      data.SetFileDropList(paths);
      results[at] = form.DoDragDrop(data, DragDropEffects.Copy | DragDropEffects.Move).ToString();
    };
    form.Shown += (sender, e) => new Thread(() => {
      try
      {
        Thread.Sleep(1000);
        Rect client;
        GetClientRect(window, out client);
        for (; at < parts.Length; at++)
        {
          var from = new Point(250, 260);
          var to = new Point((int)(client.Right * parts[at]), client.Bottom / 2);
          ClientToScreen(window, ref to);
          if (GetAncestor(WindowFromPoint(to), 2) != window)
            throw new Exception("something covers the window");
          SetCursorPos(from.X, from.Y);
          Thread.Sleep(100);
          mouse_event(2, 0, 0, 0, UIntPtr.Zero);
          for (int step = 1; step <= 20; step++)
          {
            Thread.Sleep(30);
            SetCursorPos(from.X + (to.X - from.X) * step / 20, from.Y + (to.Y - from.Y) * step / 20);
          }
          Thread.Sleep(500);
          mouse_event(4, 0, 0, 0, UIntPtr.Zero);
          for (int i = 0; i < 100 && results[at] == null; i++)
            Thread.Sleep(50);
          if (results[at] == null)
            throw new Exception("the drag never ended");
        }
      }
      catch (Exception e2) { failed = e2; }
      mouse_event(4, 0, 0, 0, UIntPtr.Zero);
      SetCursorPos(before.X, before.Y);
      form.BeginInvoke(new Action(form.Close));
    }) { IsBackground = true }.Start();
    Application.Run(form);
    if (failed != null) throw failed;
    return results;
  }

  public static int[] ClientSize(IntPtr window)
  {
    Rect client;
    GetClientRect(window, out client);
    return new[] { client.Right, client.Bottom };
  }
}
'@

[void][Drag]::SetProcessDPIAware()
$folder = Join-Path ([IO.Path]::GetTempPath()) ("evi drag " + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $folder)
$log = Join-Path $folder 'smoke.log'
$files = 'one two.txt', ([string][char]0x3042 + ' 100%.riv') | ForEach-Object {
  (New-Item -ItemType File (Join-Path $folder $_)).FullName
}
$process = Start-Process $Smoke -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.errors"
try {
  for ($i = 0; $i -lt 200 -and $process.MainWindowTitle -ne 'evi smoke'; $i++) {
    if ($process.HasExited) { throw "evi_smoke ended with $($process.ExitCode)" }
    Start-Sleep -Milliseconds 100
    $process.Refresh()
  }
  if ($process.MainWindowTitle -ne 'evi smoke') { throw 'no window came' }
  $results = [Drag]::Run($process.MainWindowHandle, $files, @(0.25, 0.75))
  $width, $height = [Drag]::ClientSize($process.MainWindowHandle)
  Start-Sleep -Milliseconds 300
  $said = Get-Content $log -Encoding UTF8
  if (($results -join ' ') -ne 'None Copy') { throw "the source heard $results" }
  if (@($said -eq 'drag end').Count -ne 2) { throw 'a drag did not end' }
  $dropped = @($said | Where-Object { $_ -like 'drop *' } | ForEach-Object { ,($_ -split ' ', 4) })
  if ((($dropped | ForEach-Object { $_[3] }) -join '|') -ne ($files -join '|')) { throw 'other files came' }
  $scale = [double](($said -like 'window *')[0] -replace '.*@|x$', '')
  foreach ($drop in $dropped) {
    if ([Math]::Abs([int]$drop[1] - $width * 0.75 / $scale) -gt 2 -or
        [Math]::Abs([int]$drop[2] - $height / 2 / $scale) -gt 2) { throw "dropped at $($drop[1]) $($drop[2])" }
  }
  'windows: passed'
} finally {
  if (-not $process.HasExited) { $process.Kill(); $process.WaitForExit() }
  Get-Content $log, "$log.errors" -Encoding UTF8 -ErrorAction SilentlyContinue
  Remove-Item -Recurse -Force $folder
}
