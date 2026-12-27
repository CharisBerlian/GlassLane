using System.ComponentModel;
using System.Diagnostics;
using System.Windows;

namespace GlassLane;

public partial class MainWindow
{
    CancellationTokenSource? pollCancel, runCancel;
    readonly SemaphoreSlim bridgeGate=new(1);
    long lastPoll;
    nint picture;
    WindowIcon? pictureIcon;
    Capture? capture;
    Task? running;
    string? activeId;
    bool settingUp; // Wi-Fi, with the cable
    internal bool FailFirstAttach; // for the automated check
    Profile inUse=new(0,0); // may differ from the settings until the picture restarts

    void RememberPhone()
    {
        if (!demo && status.Selected is { Wifi:true, Online:true } d && Device.Address(d.Id) && config.LastWifi!=d.Id) {
            config.LastWifi=d.Id;
            Save();
        }
    }

    void QueuePoll()
    {
        if (demo || closing) return;
        polling.Stop();
        if (pollCancel!=null) {
            pollCancel.Cancel();
            return;
        }
        if (WindowState==WindowState.Minimized || (session.Busy && !live)) return;
        var interval=live ? 10000 : 5000;
        polling.Interval=TimeSpan.FromMilliseconds(Math.Max(100,interval-(Environment.TickCount64-lastPoll)));
        polling.Start();
    }

    async Task Poll()
    {
        polling.Stop();
        if (pollCancel!=null || closing || demo || WindowState==WindowState.Minimized || session.Busy && !live) return;
        using var cancel=pollCancel=new();
        lastPoll=Environment.TickCount64;
        try {
            var snapshot=await Inspect(false,cancel.Token);
            if (cancel.IsCancellationRequested || Phones.IsDropDownOpen) return;
            status=snapshot;
            if (live) capture?.Add(status.Health);
            if (selected!=null && status.Selected?.Id!=selected && !session.Busy) selected=null;
            RememberPhone();
            if (!session.Busy || clean) Draw(); else RefreshStatus();
        } catch (Exception) {
            if (!cancel.IsCancellationRequested) {
                status=new([],null,new());
                RefreshStatus();
            }
        } finally {
            pollCancel=null;
            QueuePoll();
        }
    }

    async Task<Snapshot> Inspect(bool play,CancellationToken token)
    {
        await bridgeGate.WaitAsync(token);
        try {
            var folder=Bridge.Folder(config);
            var mode=config.Mode;
            var choice=activeId ?? selected;
            var last=config.LastWifi;
            return await Task.Run(()=>Bridge.Query(folder,mode,choice,last,play,!play,token),token);
        } finally { bridgeGate.Release(); }
    }

    async void Play(object sender,RoutedEventArgs e)
    {
        if (closing || !session.Send(Signal.Play)) return;
        polling.Stop();
        pollCancel?.Cancel();
        ClosePanel();
        failure=summary=null;
        settingUp=status.UsbReady;
        Numbers.Text="";
        runCancel=new();
        Draw();
        running=RunPicture(runCancel.Token);
        await running;
        runCancel.Dispose();
        runCancel=null;
        if (restart && !closing) {
            restart=false;
            Play(sender,e);
        }
    }

    void Stop(object sender,RoutedEventArgs e)
    {
        if (!session.Send(Signal.Stop)) return;
        tracking.Stop();
        pollCancel?.Cancel();
        runCancel?.Cancel();
        ClosePanel();
        Draw();
    }

    async void OnClosing(object? sender,CancelEventArgs e)
    {
        if (finished) return;
        e.Cancel=true;
        if (closing) return;
        closing=true;
        if (full) SetFull(false);
        RememberBounds();
        Save();
        polling.Stop();
        pollCancel?.Cancel();
        if (session.Busy) Stop(this,new());
        if (running!=null) await running;
        await bridgeGate.WaitAsync();
        bridgeGate.Release();
        if (!demo) await Bridge.StopAdb(Bridge.Folder(config));
        finished=true;
        await Dispatcher.InvokeAsync(Close,System.Windows.Threading.DispatcherPriority.Background);
    }

    static async Task ClosePicture(Process child,nint hwnd)
    {
        if (child.HasExited) return;
        if (hwnd==0) hwnd=Native.Find(child.Id);
        if (hwnd!=0 && Native.GetWindowThreadProcessId(hwnd,out var pid)!=0 && pid==child.Id)
            Native.PostMessage(hwnd,0x10,0,0);
        try { await child.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(3)); }
        catch (TimeoutException) {
            if (!child.HasExited) child.Kill();
            await child.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(2));
        }
    }

    async Task RunPicture(CancellationToken ct)
    {
        Stopwatch elapsed=new();
        Process? child=null;
        KillJob? job=null;
        bool started=false;
        try {
            if (demo) await Task.Delay(520,ct);
            else {
                var snapshot=await Inspect(true,ct);
                ct.ThrowIfCancellationRequested();
                if (settingUp) { settingUp=false; Draw(); }
                status=snapshot with {Health=status.Selected?.Id==snapshot.Selected?.Id ? status.Health : new()};
                RememberPhone();
                if (status.Issue!=null) { failure=status.Issue; return; }
                if (status.Selected?.Online!=true) {
                    failure=status.Selected?.State=="unauthorized" ? "Allow USB debugging on your phone, then try again." :
                        config.Mode==Mode.Wifi ? "No phone found over Wi-Fi. Connect it with a USB cable once to set it up again (needed after the phone restarts)." :
                        "No USB phone found. Check the cable and allow USB debugging.";
                    return;
                }
                activeId=status.Selected.Id;
                if (selected==null && status.Devices.Count>1) selected=activeId;
            }
            ct.ThrowIfCancellationRequested();
            var d=Native.Nearest(displays,Handle);
            var folder=demo ? AppContext.BaseDirectory : Bridge.Folder(config);
            var info=demo
                ? Bridge.StartInfo(Environment.ProcessPath!,folder,["--standin",clean ? "clean" : "game"])
                : Bridge.StartInfo(System.IO.Path.Combine(folder,"scrcpy.exe"),folder,
                    config.Arguments(status.Devices.Count>1 || selected!=null ? activeId : null,
                        d.X+(int)(20*d.Scale),d.Y+(int)(45*d.Scale))); // leaves room for the title bar
            child=new Process { StartInfo=info };
            inUse=config.Current;
            capture=new($"{config.Mode}{(clean ? ", clean window" : "")}, {inUse.Line}",demo);
            capture.Add(status.Health);
            child.OutputDataReceived+=capture.Receive;
            child.ErrorDataReceived+=capture.Receive;
            job=new();
            await Task.Run(()=>job.Start(child));
            started=true;
            var exit=child.WaitForExitAsync();
            var timeout=Stopwatch.StartNew();
            while (!exit.IsCompleted && picture==0) {
                ct.ThrowIfCancellationRequested();
                if (timeout.Elapsed>TimeSpan.FromSeconds(22)) {
                    failure="No picture arrived. Check the connection and try again.";
                    return;
                }
                picture=Native.Find(child.Id);
                if (picture==0) await Task.Delay(90,ct);
            }
            ct.ThrowIfCancellationRequested();
            if (picture!=0 && !exit.IsCompleted) {
                if (!clean) {
                    Host.Visibility=Visibility.Visible;
                    Root.UpdateLayout();
                    // The window may not be ready yet, or be replaced while it starts.
                    for (int attempt=1;;attempt++) {
                        try {
                            if (demo && attempt==1 && FailFirstAttach) throw new Win32Exception();
                            Host.Embed(picture);
                            break;
                        } catch (Win32Exception) when (attempt<=10 && !exit.IsCompleted) {
                            await Task.Delay(100,ct);
                            var found=Native.Find(child.Id);
                            if (found!=0) picture=found;
                        }
                    }
                    Host.QueueFocus();
                }
                else pictureIcon=new(picture);
                session.Send(Signal.Found);
                elapsed.Start();
                Draw();
                if (embedded) {
                    if (config.Full) SetFull(true);
                    Reveal();
                    if (WindowState!=WindowState.Minimized) tracking.Start();
                }
                lastPoll=Environment.TickCount64;
                QueuePoll();
            }
            await exit.WaitAsync(ct);
            if (!ct.IsCancellationRequested && (!elapsed.IsRunning || child.ExitCode!=0 || capture.Error!=null))
                failure=capture.Error ?? $"The picture closed unexpectedly (exit {child.ExitCode}). Check the connection.";
        } catch (OperationCanceledException) when (ct.IsCancellationRequested) {
        } catch (OperationCanceledException) {
            failure="The phone didn’t respond in time. Check the connection.";
        } catch (Exception) {
            failure=capture?.Error ?? (started ? "Windows couldn’t attach the picture. Try again." :
                                      "Couldn’t start mirroring. Check the scrcpy folder in Settings.");
        } finally {
            elapsed.Stop();
            tracking.Stop();
            polling.Stop();
            pollCancel?.Cancel();
            if (started && child!=null) {
                try { await ClosePicture(child,picture); }
                catch (Exception) { failure="The picture stopped responding and was closed."; }
                if (demo && child.HasExited) Console.WriteLine($"Demo child exit {child.ExitCode}.");
            }
            job?.Dispose();
            child?.Dispose();
            Host.Clear();
            pictureIcon?.Dispose();
            pictureIcon=null;
            picture=0;
            activeId=null;
            if (elapsed.Elapsed>TimeSpan.Zero && capture!=null)
                summary=capture.Current.Summary(elapsed.Elapsed,inUse.Quality);
            if (capture!=null) {
                capture.Write(failure==null ? summary ?? "Canceled" : "Session ended with an error.");
                if (!capture.Saved) saveIssue="Couldn’t save the session log on this PC.";
                capture.Dispose();
                capture=null;
            }
            session.Send(failure==null ? Signal.Done : Signal.Failed);
            if (full) SetFull(false);
            ClosePanel();
            Draw();
            QueuePoll();
        }
    }
}
