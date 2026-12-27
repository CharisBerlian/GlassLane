using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using System.Windows.Threading;
using Path = System.IO.Path;

namespace GlassLane;

static class Program
{
    [STAThread]
    static int Main(string[] args)
    {
        bool demo=args.Contains("--demo") || args.Contains("--check") || args.Contains("--screenshot");
        if (demo || args.Contains("--standin")) RenderOptions.ProcessRenderMode=RenderMode.SoftwareOnly;
        var app=new Application();
        if (args.Contains("--standin")) return app.Run(new StandIn(args.Contains("clean")));
        if (args.Contains("--screenshot")) {
            int pos=Array.IndexOf(args,"--screenshot")+1;
            if (pos>=args.Length) return 2;
            new MainWindow(true,true).Pictures(args[pos]);
            return 0;
        }
        var main=new MainWindow(demo);
        if (args.Contains("--check")) main.ContentRendered+=main.Check;
        return app.Run(main);
    }
}

sealed class StandIn : Window
{
    bool portrait;
    public StandIn(bool clean)
    {
        Title=clean ? "GlassLane Clean Window" : "GlassLane Demo";
        WindowStyle=clean ? WindowStyle.SingleBorderWindow : WindowStyle.None;
        ResizeMode=clean ? ResizeMode.CanResize : ResizeMode.NoResize;
        Width=660; Height=330;
        Background=Brushes.Black;
        Content=Scene(false);
        SourceInitialized+=(_,_)=>((HwndSource)PresentationSource.FromVisual(this)).AddHook(Message);
        Console.WriteLine("INFO: 116 fps (+2 frames skipped)");
        Console.WriteLine("INFO: UDP video: 7990 packets, 183 lost (2.29%), 131 recovered; 3 frames lost, 2 freezes (max 419 ms, total 578 ms)");
        PreviewKeyDown+=(_,e)=>{
            if (e.Key==System.Windows.Input.Key.R) Turn();
            if (e.Key==System.Windows.Input.Key.C) Fail();
        };
        MouseLeftButtonDown+=(_,_)=>Turn();
    }
    void Fail()
    {
        Console.Error.WriteLine("ERROR: The demo picture closed unexpectedly.");
        Application.Current.Shutdown(7);
    }
    void Turn()
    {
        portrait=!portrait;
        Content=Scene(portrait);
        // Emulate the independent resize sent by SDL after an orientation change.
        Native.SetWindowPos(new WindowInteropHelper(this).Handle,0,0,0,portrait ? 240 : 640,portrait ? 480 : 320,0x16);
        Console.WriteLine(portrait ? "INFO: 117 fps" : "INFO: 116 fps");
    }
    nint Message(nint hwnd,int msg,nint w,nint l,ref bool handled)
    {
        if (msg==0x8010) Turn();
        if (msg==0x8011) Fail();
        return 0;
    }
    internal static Viewbox Scene(bool portrait)
    {
        Color ColorOf(string hex) => (Color)ColorConverter.ConvertFromString(hex);
        Brush Paint(string hex) => new SolidColorBrush(ColorOf(hex));
        var sky=new LinearGradientBrush(ColorOf("#182646"),ColorOf("#E88C74"),90);
        sky.GradientStops.Add(new(ColorOf("#645894"),.42));
        sky.GradientStops.Add(new(ColorOf("#F1AE87"),.72));
        var canvas=new Canvas { Width=1200, Height=570, Background=sky, ClipToBounds=true };
        void Layer(string color,string shape) => canvas.Children.Add(new System.Windows.Shapes.Path {
            Fill=Paint(color),Data=Geometry.Parse(shape) });
        void Disc(double x,double y,double size,string color)
        {
            var disc=new Ellipse {Width=size, Height=size, Fill=Paint(color)};
            Canvas.SetLeft(disc,x); Canvas.SetTop(disc,y); canvas.Children.Add(disc);
        }
        Disc(666,128,214,"#15FFE2B8");
        Disc(691,153,164,"#FFF0CB");
        Layer("#855C86","M0,273 L110,252 193,283 422,223 553,291 616,265 748,337 883,286 950,308 1104,196 1200,210 V570 H0Z");
        Layer("#534977","M0,253 L160,330 356,272 470,290 522,320 578,317 767,375 931,300 1060,282 1200,240 V570 H0Z");
        Layer("#33355F","M0,230 L88,253 256,331 350,328 416,345 490,351 630,405 847,378 1075,290 1200,286 V570 H0Z");
        Layer("#23294A","M0,292 Q320,392 661,431 L840,414 1086,350 1200,292 V570 H0Z");
        Layer("#141D38","M0,349 L248,410 383,412 555,460 622,492 852,418 953,421 1200,362 V570 H0Z");
        Layer("#0C142A","M0,432 L202,472 360,476 631,551 856,512 1077,430 1200,397 V570 H0Z");
        for (int i=0;i<28;i++) Disc((i*347)%1190,(i*i*13)%165+12,i%3==0 ? 3 : 1.7,"#BBFFFFFF");
        var clock=new TextBlock {Text="12:00",Foreground=Brushes.White,FontSize=66,FontWeight=FontWeights.Light};
        Canvas.SetLeft(clock,510); Canvas.SetTop(clock,72); canvas.Children.Add(clock);
        Layer("#EBFFFFFF","M537,550 H663 V555 H537Z");
        var crop=new Grid {Width=portrait ? 280 : 1200, Height=570,ClipToBounds=true};
        var vb=new Viewbox {Child=canvas,Stretch=Stretch.UniformToFill};
        crop.Children.Add(vb);
        return new Viewbox {Child=crop,Stretch=Stretch.Uniform};
    }
}

public partial class MainWindow
{
    internal void Pictures(string directory)
    {
        Directory.CreateDirectory(directory);
        void Render(string name)
        {
            foreach (var (w,h) in new[]{(1366,768),(1920,1080),(800,520)}) {
                Root.Measure(new Size(w,h));
                Root.Arrange(new Rect(0,0,w,h));
                Root.UpdateLayout();
                var bitmap=new RenderTargetBitmap(w,h,96,96,PixelFormats.Pbgra32);
                bitmap.Render(Root);
                var encoder=new PngBitmapEncoder();
                encoder.Frames.Add(BitmapFrame.Create(bitmap));
                using var file=File.Create(Path.Combine(directory,$"{name}-{w}x{h}.png"));
                encoder.Save(file);
            }
        }
        Render("idle");
        OpenPanel(); Render("settings"); ClosePanel();
        status=Example(true); Draw(); Render("warning");
        status=Example();
        session.Send(Signal.Play); Draw(); Render("connecting");
        session.Send(Signal.Found); Draw();
        Preview.Visibility=Visibility.Visible;
        Preview.Background=Brushes.Black;
        Preview.Children.Add(StandIn.Scene(false));
        inUse=config.Current;
        Numbers.Text=$"{inUse.Quality} Mbps      {new Stats(116,7990,183,131,2).Line}";
        Render("live");
        OpenPanel(); Quality.SelectedIndex=0; Render("pending");
        LeavePanel(); Render("discarded"); discarded.Stop();
        status=Example(true); RefreshStatus(); Render("live-warning"); status=Example();
        Preview.Visibility=Visibility.Collapsed;
        session.Send(Signal.Failed);
        failure="The phone disconnected. Check the Wi-Fi connection and try again.";
        Draw(); Render("error");
        session.Reset();
        summary=new Stats(116,7990,183,131,2).Summary(TimeSpan.FromSeconds(753),8);
        Draw(); Render("summary");
        summary=null; config.Clean=true;
        session.Send(Signal.Play); session.Send(Signal.Found); Draw(); Render("clean");
    }

    internal async void Check(object? sender,EventArgs e)
    {
        ContentRendered-=Check;
        int step=10;
        async Task Until(Func<bool> ready)
        {
            var time=Stopwatch.StartNew();
            do {
                await Task.Delay(110);
                if (ready()) return;
            } while (time.ElapsedMilliseconds<4800);
            throw new Exception();
        }
        try {
            var current=Native.Nearest(displays,Handle);
            if (current.Rate!=displays.Max(d=>d.Rate)) throw new Exception();
            Console.WriteLine($"Default display verified among {displays.Count} displays, scale {current.Scale}.");
            Play(this,new());
            await Until(()=>embedded && Host.Matches() && capture?.Current.Fps==116);
            Console.WriteLine("Embedded, statistics received.");
            Native.GetWindowRect(picture,out var still);
            status=Example(true); RefreshStatus(); UpdateLayout();
            await Task.Delay(3300); // longer than the bar stays when it is not always shown
            if (LiveNotice.Visibility!=Visibility.Visible || Notice.Visibility==Visibility.Visible || Bar.Visibility!=Visibility.Visible
                || !Host.Matches() || !Native.GetWindowRect(picture,out var after) || !after.Equals(still)) throw new Exception();
            status=Example(); RefreshStatus();
            OpenPanel(); BarCheck.IsChecked=false;
            if ((string)Apply.Content!="Save") throw new Exception();
            SavePanel(this,new());
            showUntil=0;
            Native.GetCursorPos(out lastMouse);
            await Until(()=>Bar.Visibility==Visibility.Collapsed || Bar.IsMouseOver);
            if (!live) throw new Exception();
            config.Bar=true; Draw(); UpdateLayout();
            await Until(Host.Matches);
            Console.WriteLine("A notice does not move the picture. The bar stays, or hides if chosen.");
            step++;
            Native.GetWindowRect(picture,out var first);
            Width-=95;
            await Until(()=>Host.Matches() && Native.GetWindowRect(picture,out var r) && r.Width!=first.Width);
            step++;
            Rotate(this,new());
            await Until(()=>Host.Matches() && capture?.Current.Fps==117);
            Console.WriteLine("Resized and rotated.");
            if (displays.FirstOrDefault(d=>d.Id!=current.Id) is Display other) {
                var p=other.Fit(null);
                Native.SetWindowPos(Handle,0,p.X,p.Y,p.Width,p.Height,0x14);
                await Until(()=>Host.Matches() && Native.Nearest(displays,Handle).Id==other.Id &&
                    Math.Abs(VisualTreeHelper.GetDpi(Root).DpiScaleX-other.Scale)<0.01);
                Console.WriteLine($"Moved to second display, scale {other.Scale}.");
            }
            step++;
            SetFull(true);
            await Until(()=>Host.Matches() && full && Header.Visibility==Visibility.Collapsed);
            SetFull(false);
            step++;
            WindowState=WindowState.Minimized;
            await Task.Delay(200);
            WindowState=WindowState.Normal;
            await Until(Host.Matches);
            Console.WriteLine("Full screen and minimize/restore verified.");
            step++;
            Stop(this,new());
            await Until(()=>session.State==Phase.Idle && summary!=null);
            Console.WriteLine("Stopped with summary.");
            step++;
            SetClean(true);
            Play(this,new());
            await Until(()=>live && clean && picture!=0 && Native.GetParent(picture)==0);
            await Until(()=>pictureIcon?.Shown(picture)==true);
            Console.WriteLine("Clean window is independent and has our icon.");
            OpenPanel();
            if (PendingHint.Visibility==Visibility.Visible) throw new Exception();
            Quality.SelectedIndex=1;
            if (PendingHint.Visibility!=Visibility.Visible || !PendingHint.Text.Contains("12 Mbps")) throw new Exception();
            LeavePanel();
            if (config.Current.Quality!=12 || inUse.Quality!=12 || !Warning.Text.Contains("Still using 12 Mbps")) throw new Exception();
            Console.WriteLine("Unsaved quality is reported and not applied.");
            OpenPanel();
            if (PendingHint.Visibility==Visibility.Visible || Warning.Text.Length>0) throw new Exception();
            Quality.SelectedIndex=1;
            SavePanel(this,new());
            await Until(()=>live && clean && config.Current.Quality==8 && inUse.Quality==8 && !restart);
            Console.WriteLine("Settings restart succeeded.");
            Stop(this,new());
            await Until(()=>session.State==Phase.Idle);
            SetClean(false);
            step++;
            Play(this,new());
            await Until(()=>embedded && Host.Matches());
            Crash(this,new());
            await Until(()=>session.State==Phase.Error && failure?.Contains("demo picture")==true);
            Console.WriteLine("Child failure detected.");
            step++;
            FailFirstAttach=true;
            Play(this,new());
            await Until(()=>embedded && Host.Matches());
            Console.WriteLine("Retry succeeded, even with a failed first attach. Closing during playback.");
            Close();
        } catch {
            Console.Error.WriteLine($"Check failed at step {step} in {session.State}. {failure}");
            Application.Current.Shutdown(step);
        }
    }
}
