using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Shell;
using System.Windows.Threading;

namespace GlassLane;

public partial class MainWindow : Window
{
    readonly Settings config;
    readonly bool demo, shots;
    readonly Session session = new();
    readonly DispatcherTimer polling = new(), tracking = new();
    readonly List<Display> displays;
    readonly List<(FrameworkElement Row,TextBlock Value)> meters = new();
    // Header height without the resize border
    const int Caption=42;
    static readonly int[] buffers=[0,15,30,50,80], qualities=[5,8,12];
    Snapshot status = new([],null,new());
    string? selected, failure, summary, saveIssue;
    string addressAtOpen="";
    bool updating, full, closing, finished, restart;
    nint Handle => new WindowInteropHelper(this).Handle;
    bool live => session.State==Phase.Live;
    bool clean => config.Clean;
    bool embedded => live && !clean;
    WindowState oldState;
    Native.Rect restore;
    long showUntil;
    // Running for a few seconds after new values have been abandoned
    readonly System.Windows.Threading.DispatcherTimer discarded=new() { Interval=TimeSpan.FromSeconds(6) };
    System.Drawing.Point lastMouse;
    static Visibility ShowIf(bool condition) => condition ? Visibility.Visible : Visibility.Collapsed;
    Brush Tone(string key) => (Brush)FindResource(key);

    internal MainWindow(bool demo, bool shots=false)
    {
        this.demo=demo;
        this.shots=shots;
        config=demo ? new() : Storage.Load();
        InitializeComponent();
        displays=Native.Screens();
        Buffer.ItemsSource=buffers.Select(v=>$"{v} ms");
        Quality.ItemsSource=qualities.Select(v=>$"{v} Mbps");
        MonitorPicker.ItemsSource=new[]{"Automatic"}.Concat(displays.Select((m,i)=>
            $"Display {i+1}, {m.Right-m.Left} × {m.Bottom-m.Top}, {m.Rate} Hz"));
        Sound.ItemsSource=new[]{"PC only","PC and phone"};
        Sound.SelectionChanged+=(_,_)=>{ AudioHint.Visibility=ShowIf(Sound.SelectedIndex==1); ShowPending(); };
        MonitorPicker.SelectionChanged+=(_,_)=>ShowPending();
        FolderBox.TextChanged+=(_,_)=>ShowPending();
        Buffer.SelectionChanged+=(_,_)=>ShowPending();
        Quality.SelectionChanged+=(_,_)=>ShowPending();
        discarded.Tick+=(_,_)=>{ discarded.Stop(); RefreshStatus(); };
        Phones.SelectionChanged+=(_,_)=>{
            if (updating || session.Busy || Phones.SelectedIndex<0) return;
            selected=status.Devices[Phones.SelectedIndex].Id;
            status=status with { Selected=status.Devices[Phones.SelectedIndex],Health=new() };
            RememberPhone();
            RefreshStatus();
            QueuePoll();
        };
        foreach (var label in new[]{"Battery","Temperature","Phone signal","PC Wi-Fi"}) Meter(label);
        Stage.SizeChanged+=(_,_)=>SizeGlass();
        Advanced.Expanded+=(_,_)=>Dispatcher.BeginInvoke(()=>Advanced.BringIntoView(),DispatcherPriority.Loaded);
        if (demo) status=Example();
        polling.Tick+=async (_,_)=>await Poll();
        tracking.Interval=TimeSpan.FromMilliseconds(220);
        tracking.Tick+=(_,_)=>Track();
        Host.SizeChanged+=(_,_)=>Host.Fit();
        Activated+=(_,_)=>{ if (embedded && Panel.Visibility!=Visibility.Visible) Host.QueueFocus(); };
        StateChanged+=(_,_)=>{
            ZoomIcon.Text=WindowState==WindowState.Maximized ? "\uE923" : "\uE922";
            Root.Margin=!full && WindowState==WindowState.Maximized ? new Thickness(SystemParameters.WindowResizeBorderThickness.Left+4) : new();
            if (WindowState==WindowState.Minimized) {
                tracking.Stop();
                polling.Stop();
                pollCancel?.Cancel();
            } else {
                if (embedded) { tracking.Start(); Reveal(); }
                QueuePoll();
            }
        };
        SourceInitialized+=(_,_)=>{
            if (shots) return;
            Native.RoundCorners(Handle,true);
            Place();
            ((HwndSource)PresentationSource.FromVisual(this)).AddHook(SystemChange);
        };
        Loaded+=(_,_)=>{ if (!shots) { Place(); QueuePoll(); } };
        Closing+=OnClosing;
        PreviewKeyDown+=(_,e)=>{
            if (e.Key==System.Windows.Input.Key.Escape && Panel.Visibility==Visibility.Visible) LeavePanel();
            else if (embedded && (e.Key==System.Windows.Input.Key.F11 || (full && e.Key==System.Windows.Input.Key.Escape))) SetFull(!full);
        };
        Draw();
    }

    nint SystemChange(nint hwnd,int msg,nint w,nint l,ref bool handled)
    {
        if (msg==0x7e) Dispatcher.BeginInvoke(()=>{
            if (closing) return;
            displays.Clear();
            displays.AddRange(Native.Screens());
            MonitorPicker.Items.Refresh();
            if (full) CoverScreen();
            else if (WindowState==WindowState.Normal) { RememberBounds(); Place(); }
        });
        return 0;
    }
    void Place()
    {
        var d=Display.Choose(displays,config.Monitor,config.Window);
        var p=d.Fit(config.Window?.Display==d.Id ? config.Window : null);
        Native.SetWindowPos(Handle,0,p.X,p.Y,p.Width,p.Height,0x14);
    }
    void RememberBounds()
    {
        if (full || WindowState!=WindowState.Normal) return;
        var d=Native.Nearest(displays,Handle);
        if (Native.GetWindowRect(Handle,out var r)) config.Window=new(d.Id,r.Left,r.Top,r.Width,r.Height);
    }
    void CoverScreen()
    {
        var d=Native.Nearest(displays,Handle);
        Native.SetWindowPos(Handle,0,d.Left,d.Top,d.Right-d.Left,d.Bottom-d.Top,0x14);
    }
    void SetFull(bool value)
    {
        if (value==full) return;
        full=value;
        var chrome=WindowChrome.GetWindowChrome(this);
        chrome.CaptionHeight=value ? 0 : Caption;
        chrome.ResizeBorderThickness=new(value ? 0 : 6);
        if (value) {
            oldState=WindowState;
            WindowState=WindowState.Normal;
            Native.GetWindowRect(Handle,out restore);
            CoverScreen();
        } else {
            var d=Native.Nearest(displays,Handle);
            var p=d.Fit(new(d.Id,restore.Left,restore.Top,restore.Width,restore.Height));
            Native.SetWindowPos(Handle,0,p.X,p.Y,p.Width,p.Height,0x14);
            WindowState=oldState;
        }
        Draw();
        Reveal();
        Host.QueueFocus();
    }
    void FullScreen(object sender,RoutedEventArgs e) => SetFull(!full);
    void Minimize(object sender,RoutedEventArgs e) => WindowState=WindowState.Minimized;
    void Maximize(object sender,RoutedEventArgs e) =>
        WindowState=WindowState==WindowState.Maximized ? WindowState.Normal : WindowState.Maximized;
    void CloseApp(object sender,RoutedEventArgs e) => Close();
    void Rotate(object sender,RoutedEventArgs e) => Native.PostMessage(picture,0x8010,0,0);
    void Crash(object sender,RoutedEventArgs e) => Native.PostMessage(picture,0x8011,0,0);

    void Reveal()
    {
        if (!embedded) return;
        showUntil=Environment.TickCount64+2700;
        Bar.Visibility=Visibility.Visible;
    }
    void Track()
    {
        if (!embedded || WindowState==WindowState.Minimized) return;
        Host.Fit();
        if (capture!=null) Numbers.Text=$"{inUse.Quality} Mbps      {capture.Current.Line}";
        if (Native.GetCursorPos(out var mouse) && Native.GetWindowRect(Handle,out var bounds)) {
            var bottom=bounds.Bottom-mouse.Y;
            if (mouse.X>=bounds.Left && mouse.X<bounds.Right && bottom>=0 &&
                bottom<64*VisualTreeHelper.GetDpi(this).DpiScaleY &&
                (lastMouse!=mouse || Bar.IsMouseOver)) Reveal();
            lastMouse=mouse;
        }
        if (!config.Bar && Environment.TickCount64>=showUntil && !Bar.IsMouseOver)
            Bar.Visibility=Visibility.Collapsed;
    }

    void Meter(string label)
    {
        var value=new TextBlock { FontWeight=FontWeights.SemiBold };
        var row=new DockPanel { Margin=new Thickness(0,0,0,6) };
        DockPanel.SetDock(value,Dock.Right);
        row.Children.Add(value);
        row.Children.Add(new TextBlock { Text=label, Foreground=Tone("Quiet") });
        meters.Add((row,value));
        Meters.Children.Add(row);
    }
    string ModeTitle => config.Mode switch { Mode.Wifi=>"Game Wi-Fi", _=>"Game USB" };
    // As large as the space allows, in the shape of a phone lying on its side
    void SizeGlass()
    {
        var width=Math.Max(0,Math.Min(1120,Math.Min(Math.Min(Stage.ActualWidth-56,Stage.ActualWidth*.9),(Stage.ActualHeight-48)*2.1)));
        Prompt.Width=width;
        Prompt.Height=width/2.1;
        Glass.CornerRadius=new(Math.Clamp(width*.04,18,42));
    }
    // One column holds either the phone and its modes or the settings. The picture gets the space during play.
    void ShowSide()
    {
        bool settings=Panel.Visibility==Visibility.Visible;
        Home.Visibility=ShowIf(!settings);
        Side.Visibility=ShowIf(settings || !embedded);
        Side.Padding=new(0,full ? 0 : 48,0,0);
        HeaderText.Margin=new(20,0,Side.Visibility==Visibility.Visible ? 320 : 200,0);
        Gear.Background=settings ? Tone("Control") : Brushes.Transparent;
    }
    bool spinning;
    void Spin(bool value)
    {
        Progress.Visibility=ShowIf(value);
        if (value==spinning) return;
        spinning=value;
        if (!value || !SystemParameters.ClientAreaAnimation) { Sweep.BeginAnimation(TranslateTransform.XProperty,null); return; }
        var move=new DoubleAnimation(-50,150,TimeSpan.FromSeconds(1.1)) { RepeatBehavior=RepeatBehavior.Forever };
        Timeline.SetDesiredFrameRate(move,60);
        Sweep.BeginAnimation(TranslateTransform.XProperty,move);
    }
    Snapshot Example(bool weak=false)
    {
        Device d=new("","Android phone","device",config.Mode==Mode.Wifi);
        return new([d],d,new(78,35.6,weak ? -76 : -48,"2.4"));
    }
    void RefreshStatus()
    {
        var device=status.Selected;
        var health=status.Health;
        bool many=status.Devices.Count>1;
        updating=true;
        Single.Visibility=ShowIf(!many);
        Phones.Visibility=ShowIf(many);
        Phones.IsEnabled=!session.Busy;
        if (many && !Phones.IsDropDownOpen) {
            Phones.ItemsSource=status.Devices.Select((d,i)=>$"{i+1}. {d.Name} ({(d.Online ? d.Wifi ? "Wi-Fi" : "USB" : "offline")})").ToArray();
            Phones.SelectedIndex=status.Devices.FindIndex(d=>d.Id==device?.Id);
        }
        updating=false;
        bool setup=device==null && status.UsbReady;
        Phone.Text=device?.Name ?? (setup ? "Phone on USB" : "No phone connected");
        LinkRow.Visibility=ShowIf(device!=null || setup);
        Link.Text=setup ? "Wi-Fi isn’t set up yet" : device?.Online!=true ? "Not connected" :
            (device.Wifi ? "Connected by Wi-Fi" : "Connected by USB")+(demo ? " (demo)" : "");
        Dot.Fill=Tone(device?.Online==true ? "Good" : "Outline");
        string?[] readings=[
            health.Battery is int b ? $"{b}%" : null,
            health.Temp is double t ? $"{t:0.#} °C" : null,
            health.Signal is int s ? $"{s} dBm" : null,
            health.Band is string band ? $"{band} GHz" : null];
        for (int i=0;i<meters.Count;i++) {
            meters[i].Value.Text=readings[i] ?? "";
            meters[i].Row.Visibility=ShowIf(readings[i]!=null);
        }
        Warning.Text=string.Join("   ",health.Warnings(!string.IsNullOrWhiteSpace(config.PreferredNetwork),config.Mode==Mode.Wifi)
            .Append(discarded.IsEnabled ? $"Your new settings weren’t saved. Still using {Applied.Line}." : null)
            .Append(saveIssue).Where(v=>v!=null));
        // During play, a notice must never move or resize the picture
        LiveWarning.Text=FullWarning.Text=Warning.Text;
        LiveNotice.ToolTip=Warning.Text;
        bool any=Warning.Text.Length>0;
        Notice.Visibility=ShowIf(any && !embedded);
        LiveNotice.Visibility=ShowIf(any && embedded);
        FullNotice.Visibility=ShowIf(any && embedded && full);
    }
    void Draw()
    {
        var state=session.State;
        bool busy=session.Busy;
        Header.Visibility=ShowIf(!full);
        // The gap keeps the window edges free for resizing
        Middle.Margin=embedded && !full ? new Thickness(6,0,6,6) : new();
        Stage.Background=embedded ? Brushes.Black : null;
        // Square corners during play, so that Windows has nothing to clip around the picture
        if (!shots) Native.RoundCorners(Handle,!embedded);
        Bar.Visibility=ShowIf(embedded);
        Numbers.Visibility=ShowIf(config.Stats);
        FullLabel.Text=full ? "Exit full screen" : "Full screen";
        DemoRotate.Visibility=DemoCrash.Visibility=ShowIf(demo);
        Host.Visibility=ShowIf(embedded && !shots);
        Prompt.Visibility=ShowIf(!embedded);
        ShowSide();
        Spin(state is Phase.Connecting or Phase.Stopping);
        Modes.IsEnabled=CleanCheck.IsEnabled=!busy;
        CleanCheck.IsChecked=clean;
        ModeName.Visibility=ShowIf(embedded);
        ModeName.Text=ModeTitle+(demo ? " (demo)" : "");
        Gear.IsEnabled=!busy || live;
        for (int i=0;i<Modes.Children.Count;i++) {
            ((RadioButton)Modes.Children[i]).IsChecked=i==(int)config.Mode;
        }
        Headline.Text=state switch {
            Phase.Error=>"Couldn’t mirror your phone",
            Phase.Connecting=>"Connecting…",
            Phase.Stopping=>"Stopping…",
            Phase.Live=>"Clean window is open",
            _=>summary!=null ? "Session ended" :
                status.Selected?.Online==true ? "Ready to play" :
                status.UsbReady ? "Set up Wi-Fi" : "Connect your phone"
        };
        Detail.Text=state switch {
            Phase.Error=>failure,
            Phase.Connecting=>demo ? "Starting the demo picture." : settingUp ? "Setting up Wi-Fi. Keep the cable connected." : "Waiting for the first frame.",
            Phase.Stopping=>"Closing the picture.",
            Phase.Live=>"Move and resize it like any other window. Alt+F is full screen. In OBS, capture “GlassLane Clean Window”."+
                         (config.Stats && capture?.Current.Fps is int fps ? $"\n{inUse.Quality} Mbps, {fps} fps" : ""),
            _=>summary ?? (status.Selected?.Online==true ?
                    clean ? "Press Play to open a window with only the picture." : "Press Play to show your phone screen here." :
                status.UsbReady ? "Phone found on USB. Press Play to set up Wi-Fi, then you can unplug the cable." :
                config.Mode==Mode.Wifi ? "Connect your phone with a USB cable once to set up Wi-Fi." : "Connect a USB cable, then press Play.")
        };
        PlayButton.Visibility=ShowIf(!busy);
        PlayLabel.Text=state==Phase.Error ? "Retry" : "Play";
        CancelButton.Visibility=ShowIf(busy && state!=Phase.Stopping);
        CancelButton.Content=live ? "Stop" : "Cancel";
        RefreshStatus();
    }

    void ChangeMode(object sender,RoutedEventArgs e)
    {
        if (session.Busy) return;
        var mode=(Mode)int.Parse((string)((FrameworkElement)sender).Tag);
        if (config.Mode==mode) return;
        config.Mode=mode;
        selected=null;
        summary=null;
        status=demo ? Example() : new([],null,new());
        if (session.State==Phase.Error) session.Reset();
        if (Panel.Visibility==Visibility.Visible) OpenPanel();
        Save();
        Draw();
        QueuePoll();
    }
    void ChangeClean(object sender,RoutedEventArgs e) => SetClean(CleanCheck.IsChecked==true);
    void SetClean(bool value)
    {
        if (session.Busy || config.Clean==value) return;
        config.Clean=value;
        summary=null;
        if (session.State==Phase.Error) session.Reset();
        Save();
        Draw();
    }
    void ToggleSettings(object sender,RoutedEventArgs e)
    {
        if (Panel.Visibility==Visibility.Visible) LeavePanel(); else OpenPanel();
    }
    Profile Applied => live ? inUse : config.Current;
    Profile? Picked => Buffer.SelectedIndex<0 || Quality.SelectedIndex<0 ? null :
        new(buffers[Buffer.SelectedIndex],qualities[Quality.SelectedIndex]);
    bool Pending => Picked is { } p && p!=Applied;
    string PickedMonitor => MonitorPicker.SelectedIndex>0 ? displays[MonitorPicker.SelectedIndex-1].Id : "";
    // The other settings apply without interrupting the picture
    bool Restarts => live && (Pending || (Sound.SelectedIndex==1)!=config.Both || FolderBox.Text.Trim()!=config.Folder
                              || (clean && PickedMonitor!=config.Monitor));
    void ShowPending()
    {
        PendingHint.Visibility=ShowIf(Pending);
        Apply.Content=Restarts ? "Save and restart picture" : "Save";
        PendingHint.Text=live ? $"Still using {Applied.Line}. Press “Save and restart picture” to switch."
                              : $"Not saved yet. Current: {Applied.Line}.";
    }
    void LeavePanel()
    {
        bool lost=Pending;
        ClosePanel();
        if (lost) { discarded.Stop(); discarded.Start(); RefreshStatus(); }
    }
    void ClosePanel()
    {
        Panel.Visibility=Visibility.Collapsed;
        ShowSide();
        Host.QueueFocus();
    }
    void OpenPanel()
    {
        if (discarded.IsEnabled) { discarded.Stop(); RefreshStatus(); }
        Buffer.SelectedIndex=Array.IndexOf(buffers,config.Current.Buffer);
        Quality.SelectedIndex=Array.IndexOf(qualities,config.Current.Quality);
        Sound.SelectedIndex=config.Both ? 1 : 0;
        MonitorPicker.SelectedIndex=displays.FindIndex(d=>d.Id==config.Monitor)+1;
        FullscreenCheck.IsChecked=config.Full;
        StatsCheck.IsChecked=config.Stats;
        BarCheck.IsChecked=config.Bar;
        Network.Text=config.PreferredNetwork;
        Address.Text=addressAtOpen=config.LastWifi;
        AddressIssue.Visibility=Visibility.Collapsed;
        FolderBox.Text=config.Folder;
        BufferLabel.Text=$"Buffer in {ModeTitle}";
        QualityLabel.Text=$"Quality in {ModeTitle}";
        Advanced.IsExpanded=false;
        ShowPending();
        Panel.Visibility=Visibility.Visible;
        ShowSide();
    }
    void SavePanel(object sender,RoutedEventArgs e)
    {
        var address=Address.Text.Trim();
        if (address.Length>0 && !Device.Address(address)) {
            Advanced.IsExpanded=true;
            AddressIssue.Visibility=Visibility.Visible;
            UpdateLayout();
            Address.Focus();
            return;
        }
        bool replace=Restarts;
        if (address!=addressAtOpen) config.LastWifi=address;
        config.Profiles[(int)config.Mode]=new(buffers[Buffer.SelectedIndex],qualities[Quality.SelectedIndex]);
        config.Both=Sound.SelectedIndex==1;
        config.Full=FullscreenCheck.IsChecked==true;
        config.Stats=StatsCheck.IsChecked==true;
        config.Bar=BarCheck.IsChecked==true;
        config.Folder=FolderBox.Text.Trim();
        config.PreferredNetwork=Network.Text.Trim();
        var monitor=PickedMonitor;
        if (monitor!=config.Monitor) {
            config.Monitor=monitor;
            config.Window=null;
            WindowState=WindowState.Normal;
            Place();
        }
        ClosePanel();
        Save();
        if (replace) { restart=true; Stop(sender,e); }
        else { Draw(); Reveal(); QueuePoll(); }
    }
    void Save()
    {
        if (!demo && !Storage.Save(config)) saveIssue="Couldn’t save settings on this PC.";
    }
}
