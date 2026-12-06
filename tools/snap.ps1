# Capture the recomp's main window to a PNG (PrintWindow, so it works even
# when the window is covered by other windows).
# Usage: powershell -File tools/snap.ps1 <out.png> [process name]
param([string]$Out, [string]$Name = "wa_recomp")
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public class Snap {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
}
'@
$p = Get-Process $Name -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $p -or $p.MainWindowHandle -eq 0) { "no window"; exit 1 }
$r = New-Object Snap+RECT
[void][Snap]::GetWindowRect($p.MainWindowHandle, [ref]$r)
$w = $r.R - $r.L; $h = $r.B - $r.T
$bmp = New-Object Drawing.Bitmap $w, $h
$g = [Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
[void][Snap]::PrintWindow($p.MainWindowHandle, $dc, 2)  # PW_RENDERFULLCONTENT
$g.ReleaseHdc($dc); $g.Dispose()
$bmp.Save($Out, [Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
"saved {0}x{1} '{2}'" -f $w, $h, $p.MainWindowTitle
