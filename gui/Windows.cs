using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using Microsoft.Win32.SafeHandles;

namespace GlassLane;

static class Native
{
    const string User = "user32.dll";
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect
    {
        public int Left, Top, Right, Bottom;
        public int Width => Right-Left;
        public int Height => Bottom-Top;
    }
    [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)]
    struct MonitorInfo
    {
        public int Size;
        public Rect Bounds, Work;
        public int Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string Device;
    }
    public delegate bool WindowCallback(nint hwnd,nint data);
    delegate bool MonitorCallback(nint monitor,nint dc,nint rect,nint arg);
    [DllImport(User)] static extern bool EnumDisplayMonitors(nint dc,nint clip,MonitorCallback callback,nint data);
    [DllImport(User,CharSet=CharSet.Unicode)] static extern bool GetMonitorInfo(nint monitor,ref MonitorInfo info);
    [DllImport(User,CharSet=CharSet.Unicode)] static extern bool EnumDisplaySettings(string name,int mode,[In, Out] byte[] settings);
    [DllImport("Shcore.dll")] static extern int GetDpiForMonitor(nint monitor,int type,out uint x,out uint y);
    [DllImport(User)] public static extern bool GetWindowRect(nint hwnd,out Rect r);
    [DllImport(User)] public static extern bool SetWindowPos(nint hwnd,nint after,int x,int y,int width,int height,uint flags);
    [DllImport(User)] public static extern bool PostMessage(nint hwnd,int msg,nint w,nint l);
    [DllImport(User)] public static extern bool IsWindowVisible(nint hwnd);
    [DllImport(User)] public static extern bool IsWindow(nint hwnd);
    [DllImport(User)] public static extern nint GetParent(nint hwnd);
    [DllImport(User)] static extern bool EnumWindows(WindowCallback callback,nint data);
    [DllImport(User)] public static extern uint GetWindowThreadProcessId(nint hwnd,out int pid);
    [DllImport(User)] static extern int GetWindowTextLengthW(nint hwnd);
    [DllImport(User)] public static extern nint SetFocus(nint hwnd);
    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(nint hwnd,int attribute,ref int value,int size);
    // Windows 11 only; Windows 10 returns an error, which is harmless
    public static void RoundCorners(nint hwnd,bool round)
    {
        int value=round ? 2 : 1;
        if (hwnd!=0) DwmSetWindowAttribute(hwnd,33,ref value,4);
    }
    [DllImport(User)] public static extern bool GetCursorPos(out System.Drawing.Point pt);
    [DllImport(User,CharSet=CharSet.Unicode)] public static extern nint CreateWindowEx(int ex,string cls,string title,
        uint style,int x,int y,int w,int h,nint parent,nint menu,nint instance,nint param);
    [DllImport(User)] public static extern bool DestroyWindow(nint hwnd);
    [DllImport(User,SetLastError=true)] public static extern nint SetParent(nint hwnd,nint parent);
    [DllImport(User)] public static extern int GetWindowLongW(nint hwnd,int index);
    [DllImport(User,SetLastError=true)] public static extern int SetWindowLongW(nint hwnd,int index,int value);

    public static List<Display> Screens()
    {
        var list = new List<Display>();
        EnumDisplayMonitors(0,0,(h,_,_,_)=>{
            var mi = new MonitorInfo { Size=Marshal.SizeOf<MonitorInfo>() };
            if (!GetMonitorInfo(h,ref mi)) return true;
            // DEVMODEW.dmSize and dmDisplayFrequency (Win32 ABI).
            byte[] settings = new byte[220];
            settings[68]=220;
            int rate=EnumDisplaySettings(mi.Device,-1,settings) ? BitConverter.ToInt32(settings,184) : 0;
            double scale=GetDpiForMonitor(h,0,out var dpi,out _)==0 ? dpi/96d : 1;
            var a=mi.Work;
            var b=mi.Bounds;
            list.Add(new(mi.Device,a.Left,a.Top,a.Width,a.Height,rate,scale,b.Left,b.Top,b.Right,b.Bottom));
            return true;
        },0);
        if (list.Count==0) list.Add(new("",0,0,1024,720,0,1,0,0,1024,720));
        return list;
    }

    public static Display Nearest(List<Display> all,nint hwnd)
    {
        GetWindowRect(hwnd,out var r);
        return all.MaxBy(d=> Math.Max(0,Math.Min(r.Right,d.Right)-Math.Max(r.Left,d.Left))
                           * Math.Max(0,Math.Min(r.Bottom,d.Bottom)-Math.Max(r.Top,d.Top)))!;
    }

    public static nint Find(int process)
    {
        nint found=0;
        EnumWindows((hwnd,_)=>{
            GetWindowThreadProcessId(hwnd,out var id);
            if (process==id && IsWindowVisible(hwnd) && GetWindowTextLengthW(hwnd)>0) {
                found=hwnd;
                return false;
            }
            return true;
        },0);
        return found;
    }
}

// Our icon on the clean window, which belongs to scrcpy
sealed class WindowIcon : IDisposable
{
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern uint PrivateExtractIconsW(
        string file,int index,int width,int height,out nint icon,out uint id,uint count,uint flags);
    [DllImport("user32.dll")] static extern bool DestroyIcon(nint icon);
    [DllImport("user32.dll")] static extern int GetSystemMetricsForDpi(int index,uint dpi);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(nint hwnd);
    [DllImport("user32.dll")] static extern nint SendMessageTimeoutW(nint hwnd,int msg,nint w,nint l,uint flags,uint ms,out nint result);
    readonly nint[] icons=new nint[2]; // small for the title bar, big for the taskbar
    public WindowIcon(nint hwnd)
    {
        for (int kind=0;kind<2;kind++) {
            int size=GetSystemMetricsForDpi(kind==0 ? 49 : 11,Math.Max(96,GetDpiForWindow(hwnd)));
            if (PrivateExtractIconsW(Environment.ProcessPath!,0,size,size,out icons[kind],out _,1,0)!=1) icons[kind]=0;
            if (icons[kind]!=0) Native.PostMessage(hwnd,0x80,kind,icons[kind]);
        }
    }
    public bool Shown(nint hwnd) => icons.Select((icon,kind)=>icon!=0 &&
        SendMessageTimeoutW(hwnd,0x7f,kind,0,2,500,out var used)!=0 && used==icon).All(v=>v);
    public void Dispose() { foreach (var icon in icons) if (icon!=0) DestroyIcon(icon); }
}

sealed class PictureHost : HwndHost
{
    public nint Picture { get; private set; }

    protected override HandleRef BuildWindowCore(HandleRef parent)
    {
        var host=Native.CreateWindowEx(0,"STATIC","",0x56000004,0,0,1,1,parent.Handle,0,0,0);
        if (host==0) throw new Win32Exception();
        return new(this,host);
    }
    protected override void DestroyWindowCore(HandleRef hwnd) => Native.DestroyWindow(hwnd.Handle);
    public void Embed(nint picture)
    {
        int style=Native.GetWindowLongW(picture,-16);
        // WS_CHILD without popup, caption, resizing frame or system menu.
        Native.SetWindowLongW(picture,-16,(style & ~unchecked((int)0x80CF0000)) | 0x40000000);
        Native.SetParent(picture,Handle);
        if (Native.GetParent(picture)!=Handle) throw new Win32Exception();
        Picture=picture;
        Fit(true);
        FocusPicture();
    }
    public void FocusPicture()
    {
        if (Picture!=0 && Native.IsWindow(Picture)) Native.SetFocus(Picture);
    }
    // WPF takes the focus back while it handles an activation, so run after it.
    public void QueueFocus() => Dispatcher.BeginInvoke(FocusPicture,System.Windows.Threading.DispatcherPriority.ContextIdle);
    protected override nint WndProc(nint hwnd,int msg,nint w,nint l,ref bool handled)
    {
        // WM_SETFOCUS on the host, or WM_PARENTNOTIFY for a click on the picture:
        // a child window of another process does not take the focus by itself.
        if (msg==0x7 || (msg==0x210 && (w & 0xFFFF) is 0x201 or 0x204 or 0x207)) QueueFocus();
        return base.WndProc(hwnd,msg,w,l,ref handled);
    }
    public void Clear() => Picture=0;
    public bool Matches()
    {
        return Picture!=0 && Native.GetParent(Picture)==Handle &&
            Native.GetWindowRect(Handle,out var host) && Native.GetWindowRect(Picture,out var child) &&
            host.Width>0 && host.Equals(child);
    }
    public void Fit(bool frame=false)
    {
        if (Picture==0 || !IsVisible || Native.GetParent(Picture)!=Handle || (!frame && Matches())) return;
        if (Native.GetWindowRect(Handle,out var r) && r.Width>0 && r.Height>0)
            Native.SetWindowPos(Picture,0,0,0,r.Width,r.Height,frame ? 0x4074u : 0x4014u);
    }
}

sealed class KillJob : IDisposable
{
    [DllImport("kernel32.dll",SetLastError=true)] static extern SafeFileHandle CreateJobObjectW(nint sa,nint name);
    [DllImport("kernel32.dll",SetLastError=true)] static extern bool SetInformationJobObject(
        SafeFileHandle job,int kind,byte[] data,int length);
    [DllImport("kernel32.dll",SetLastError=true)] static extern bool AssignProcessToJobObject(SafeFileHandle job,nint process);
    readonly SafeFileHandle job=CreateJobObjectW(0,0);
    public KillJob()
    {
        // x64 JOBOBJECT_EXTENDED_LIMIT_INFORMATION, BasicLimitInformation.LimitFlags.
        var limits=new byte[144];
        BitConverter.GetBytes(0x2000).CopyTo(limits,16); // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if (job.IsInvalid || !SetInformationJobObject(job,9,limits,limits.Length)) {
            job.Dispose();
            throw new Win32Exception();
        }
    }
    public void Start(Process p)
    {
        if (!p.Start()) throw new Win32Exception();
        if (!AssignProcessToJobObject(job,p.Handle)) {
            try { p.Kill(); } catch (Exception) { }
            throw new Win32Exception();
        }
        p.BeginOutputReadLine();
        p.BeginErrorReadLine();
    }
    public void Dispose() => job.Dispose();
}
