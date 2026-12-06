# Send input to the recomp's window with PostMessage, so tests never move the
# real mouse or steal focus from whatever the user is doing. Input goes to the
# deepest child window under the point (WA's frontend screens are child
# dialogs), as a real click would.
# Usage: powershell -File tools/poke.ps1 click <x> <y>   (main window client coords)
#        powershell -File tools/poke.ps1 key <RETURN|ESCAPE|SPACE|hex VK>
#        powershell -File tools/poke.ps1 tree           (list child windows)
param([string]$Kind, [string]$A, [string]$B, [string]$Name = "wa_recomp")
Add-Type @'
using System; using System.Text; using System.Runtime.InteropServices;
public class Poke {
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint c, uint t);
  [DllImport("user32.dll")] public static extern IntPtr ChildWindowFromPointEx(IntPtr h, POINT p, uint f);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool ScreenToClient(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern IntPtr GetFocus();
  [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  public delegate bool CB(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr h, CB cb, IntPtr l);
  public static string Desc(IntPtr h) {
    var c = new StringBuilder(256); var t = new StringBuilder(256); RECT r;
    GetClassName(h, c, 256); GetWindowText(h, t, 256); GetWindowRect(h, out r);
    return String.Format("{0:X8} {1} '{2}' vis={3} [{4},{5} {6}x{7}]", h.ToInt64(), c, t,
      IsWindowVisible(h), r.L, r.T, r.R - r.L, r.B - r.T);
  }
}
'@
$p = Get-Process $Name -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $p -or $p.MainWindowHandle -eq 0) { "no window"; exit 1 }
$top = $p.MainWindowHandle

function Get-Target([int]$x, [int]$y) {
  # Walk down to the deepest visible, enabled child under the point.
  $h = $top; $pt = New-Object Poke+POINT; $pt.X = $x; $pt.Y = $y
  [void][Poke]::ClientToScreen($top, [ref]$pt); $scr = $pt
  while ($true) {
    $c = New-Object Poke+POINT; $c.X = $scr.X; $c.Y = $scr.Y
    [void][Poke]::ScreenToClient($h, [ref]$c)
    $child = [Poke]::ChildWindowFromPointEx($h, $c, 5)  # skip invisible + disabled
    if ($child -eq [IntPtr]::Zero -or $child -eq $h) { return @($h, $c) }
    $h = $child
  }
}

switch ($Kind) {
  "tree" {
    "top " + [Poke]::Desc($top)
    [void][Poke]::EnumChildWindows($top, { param($h, $l) "  " + [Poke]::Desc($h) | Write-Output; $true }, [IntPtr]::Zero)
  }
  "click" {
    $t = Get-Target ([int]$A) ([int]$B); $h = $t[0]; $c = $t[1]
    $l = [IntPtr](($c.Y -shl 16) -bor ($c.X -band 0xFFFF))
    [void][Poke]::PostMessage($h, 0x0200, [IntPtr]0, $l)   # WM_MOUSEMOVE
    [void][Poke]::PostMessage($h, 0x0201, [IntPtr]1, $l)   # WM_LBUTTONDOWN
    Start-Sleep -Milliseconds 80
    [void][Poke]::PostMessage($h, 0x0202, [IntPtr]0, $l)   # WM_LBUTTONUP
    "clicked {0},{1} -> {2}" -f $c.X, $c.Y, [Poke]::Desc($h)
  }
  "key" {
    $vk = @{ RETURN = 0x0D; ESCAPE = 0x1B; SPACE = 0x20 }[$A]
    if (-not $vk) { $vk = [Convert]::ToInt32($A, 16) }
    $sc = [Poke]::MapVirtualKey($vk, 0)
    $t = Get-Target 320 240; $h = $t[0]
    [void][Poke]::PostMessage($h, 0x0100, [IntPtr]$vk, [IntPtr](1 -bor ($sc -shl 16)))
    Start-Sleep -Milliseconds 80
    [void][Poke]::PostMessage($h, 0x0101, [IntPtr]$vk, [IntPtr](1 -bor ($sc -shl 16) -bor 0xC0000000))
    "key $A -> " + [Poke]::Desc($h)
  }
}
