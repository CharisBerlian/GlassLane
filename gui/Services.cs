using System.Diagnostics;
using System.IO;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace GlassLane;

static class Storage
{
    static readonly string Root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"GlassLane");
    static readonly string Config = Path.Combine(Root,"settings.json");
    public static Settings Load()
    {
        try {
            var s = JsonSerializer.Deserialize<Settings>(File.ReadAllText(Config))?.Upgrade();
            if (s?.Valid() == true) return s;
        } catch (Exception) { }
        return new();
    }
    public static bool Save(Settings s)
    {
        try {
            Directory.CreateDirectory(Root);
            string temp = Config + "." + Environment.ProcessId;
            File.WriteAllText(temp, JsonSerializer.Serialize(s));
            File.Move(temp, Config, true);
            return true;
        } catch (Exception) { return false; }
    }
    public static StreamWriter? OpenLog(string title)
    {
        try {
            var dir = Directory.CreateDirectory(Path.Combine(Root,"Logs"));
            foreach (var old in dir.GetFiles("session-*.log").OrderByDescending(f=>f.Name).Skip(19))
                old.Delete();
            var writer = File.CreateText(Path.Combine(dir.FullName,$"session-{DateTime.UtcNow:yyyyMMdd-HHmmss-fff}-{Environment.ProcessId}.log"));
            writer.WriteLine($"{DateTime.UtcNow:u}  {title}");
            return writer;
        } catch (Exception) { return null; }
    }
}

// UsbReady: no Wi-Fi phone yet, but one could be set up with the connected cable
record Snapshot(List<Device> Devices, Device? Selected, Readings Health, string? Issue = null, bool UsbReady = false);
static class Bridge
{
    public static string Folder(Settings s)
    {
        if (!string.IsNullOrWhiteSpace(s.Folder)) return s.Folder.Trim().Trim('"');
        // In a release, then in a development checkout
        string packaged = Path.Combine(AppContext.BaseDirectory,"scrcpy");
        string local = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory,@"..\dist-stage2"));
        return !File.Exists(Path.Combine(packaged,"scrcpy.exe")) && File.Exists(Path.Combine(local,"scrcpy.exe")) ? local : packaged;
    }
    public static ProcessStartInfo StartInfo(string file, string folder, IEnumerable<string> args)
    {
        var info = new ProcessStartInfo(file) {
            WorkingDirectory=folder, CreateNoWindow=true, UseShellExecute=false,
            RedirectStandardOutput=true, RedirectStandardError=true
        };
        foreach (var a in args) info.ArgumentList.Add(a);
        // Our own ADB server: on the usual port (5037), other programs with another
        // version of adb would stop it, and we would stop theirs.
        info.Environment["ANDROID_ADB_SERVER_PORT"]=AdbPort.ToString();
        info.Environment.Remove("ANDROID_ADB_SERVER_ADDRESS");
        info.Environment.Remove("ADB_SERVER_SOCKET");
        return info;
    }

    static async Task<string> Read(ProcessStartInfo info, CancellationToken ct, int ms=4000)
    {
        using var p = Process.Start(info) ?? throw new IOException();
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(ct);
        limit.CancelAfter(ms);
        try {
            var stdout = p.StandardOutput.ReadToEndAsync(limit.Token);
            var stderr = p.StandardError.ReadToEndAsync(limit.Token);
            await p.WaitForExitAsync(limit.Token);
            await stderr;
            return await stdout;
        } catch {
            try { if (!p.HasExited) p.Kill(); } catch (Exception) { }
            throw;
        }
    }

    const int AdbPort=15037;
    static bool adbStarted, wifiTried;

    static async Task<bool> AdbAnswers(CancellationToken ct)
    {
        // Windows takes 2 seconds to report a closed port, an open one answers at once
        using var limit=CancellationTokenSource.CreateLinkedTokenSource(ct);
        limit.CancelAfter(150);
        try {
            using var client=new TcpClient();
            await client.ConnectAsync("127.0.0.1",AdbPort,limit.Token);
            return true;
        } catch (Exception) when (!ct.IsCancellationRequested) { return false; }
    }

    // Run the server directly: "adb start-server" first waits about 5 seconds for one that
    // does not exist. Without redirection, because the server outlives this call.
    static async Task StartAdb(string adb,string folder,CancellationToken ct)
    {
        if (adbStarted) return;
        if (!await AdbAnswers(ct)) {
            var info=StartInfo(adb,folder,["nodaemon","server"]);
            info.RedirectStandardOutput=info.RedirectStandardError=false;
            using var p=Process.Start(info) ?? throw new IOException();
            var wait=Stopwatch.StartNew();
            while (!await AdbAnswers(ct)) {
                if (p.HasExited || wait.ElapsedMilliseconds>10000) throw new IOException();
                await Task.Delay(50,ct);
            }
        }
        adbStarted=true;
    }

    // Nobody else uses our server, and it would keep the USB phone from other programs
    public static async Task<bool> StopAdb(string folder)
    {
        if (!adbStarted) return true;
        using var self=Process.GetCurrentProcess();
        if (Process.GetProcessesByName(self.ProcessName).Length>1) return false; // used by another window
        try { await Read(StartInfo(Path.Combine(folder,"adb.exe"),folder,["kill-server"]),default,3000); }
        catch (Exception) { }
        adbStarted=false;
        return true;
    }

    // Ask the ADB server of other programs. Running adb.exe instead could replace that server.
    static async Task<string> AskOthers(string request,CancellationToken ct)
    {
        using var limit=CancellationTokenSource.CreateLinkedTokenSource(ct);
        limit.CancelAfter(1500);
        try {
            using var client=new TcpClient();
            await client.ConnectAsync("127.0.0.1",5037,limit.Token);
            using var stream=client.GetStream();
            await stream.WriteAsync(Encoding.ASCII.GetBytes($"{request.Length:x4}{request}"),limit.Token);
            using var reader=new StreamReader(stream);
            var reply=await reader.ReadToEndAsync(limit.Token);
            return reply.StartsWith("OKAY") && reply.Length>=8 ? reply[8..] : ""; // status, length
        } catch (Exception) when (!ct.IsCancellationRequested) { return ""; }
    }

    public static async Task<Snapshot> Query(string folder, Mode mode, string? selection, string last,
                                             bool reconnect, bool details, CancellationToken ct)
    {
        string adb = Path.Combine(folder,"adb.exe");
        if (!Path.IsPathFullyQualified(folder) || !File.Exists(adb) || !File.Exists(Path.Combine(folder,"scrcpy.exe")))
            return new([],null,new(),"Choose the folder with scrcpy.exe and adb.exe in Settings.");
        Task<string> Adb(params string[] args) => Read(StartInfo(adb,folder,args),ct);
        bool fresh = !adbStarted;
        await StartAdb(adb,folder,ct);
        List<Device> cabled = [];
        async Task<List<Device>> List()
        {
            var all = Device.Parse(await Adb("devices","-l"));
            cabled = all.Where(d => !d.Wifi).ToList();
            return all.Where(d => d.Wifi == (mode==Mode.Wifi)).ToList();
        }
        if (mode==Mode.Wifi && !wifiTried) {
            // A new server does not know the phone used last time
            wifiTried=true;
            if (!reconnect && Device.Address(last)) {
                try { await Adb("connect",last); }
                catch (Exception) when (!ct.IsCancellationRequested) { }
            }
        }
        var list = await List();
        for (int attempt=0; fresh && mode==Mode.Usb && attempt<5 && !cabled.Any(d => d.Online); attempt++) {
            // A new server needs a moment to find the phone on the cable
            await Task.Delay(250,ct);
            list = await List();
        }
        Device? Pick() => list.Find(d => d.Id==selection) ?? list.Find(d => d.Online && d.Id==last)
                       ?? list.Find(d => d.Online) ?? list.FirstOrDefault();
        var selected = Pick();
        if (reconnect && mode==Mode.Wifi && (selected==null || selected.State=="offline")) {
            var address = selected?.Id ?? last;
            if (Device.Address(address)) {
                if (selected != null) await Adb("disconnect",address);
                // The phone may have another address, or need to be set up again
                try { await Adb("connect",address); }
                catch (Exception) when (!ct.IsCancellationRequested) { }
                list = await List();
                selected = Pick();
            }
        }
        if (reconnect && selected?.Online!=true && cabled.Count==0) {
            // Only one ADB server can use the phone's cable. The user wants it here, so take
            // it back, and restart ours: it does not notice when the cable becomes free.
            bool taken = Device.Parse(await AskOthers("host:devices",ct)).Any(d => !d.Wifi);
            if (taken) await AskOthers("host:kill",ct);
            if ((taken || mode==Mode.Usb) && await StopAdb(folder)) {
                await StartAdb(adb,folder,ct);
                for (int attempt=0; attempt<8 && !cabled.Any(d => d.Online); attempt++) {
                    await Task.Delay(400,ct);
                    list = await List();
                }
                selected = Pick();
            }
        }
        bool usbReady = mode==Mode.Wifi && selected?.Online!=true && cabled.Count==1 && cabled[0].Online;
        if (reconnect && usbReady) {
            // Until the phone restarts, it accepts (authorized) debugging connections over Wi-Fi.
            var usb = cabled[0].Id;
            var ip = Device.WifiIp(await Adb("-s",usb,"shell","ip -f inet addr show wlan0"));
            if (ip == null) return new(list,null,new(),"Turn on Wi-Fi on your phone, then try again.");
            await Adb("-s",usb,"tcpip","5555");
            var address = ip+":5555";
            for (int attempt=0; attempt<8 && selected?.Online!=true; attempt++) {
                // The phone restarts its debugging service
                await Task.Delay(700,ct);
                try { await Adb("connect",address); }
                catch (Exception) when (!ct.IsCancellationRequested) { continue; }
                list = await List();
                selected = list.Find(d => d.Id==address);
            }
            if (selected?.Online!=true)
                return new(list,null,new(),"Couldn’t reach your phone over Wi-Fi. Connect the phone and the PC to the same network, then try again.");
            selection = address;
        }
        if (selection != null && selected?.Id != selection && reconnect)
            return new(list,null,new(),"The selected phone disconnected. Choose a phone and try again.");
        string pc="", phone="";
        if (details) {
            if (selected?.Online==true) {
                try { phone=await Adb("-s",selected.Id,"shell","dumpsys battery; cmd wifi status"); }
                catch (Exception) when (!ct.IsCancellationRequested) { }
            }
            try { pc=await Read(StartInfo(Path.Combine(Environment.SystemDirectory,"netsh.exe"),folder,
                                         ["wlan","show","interfaces"]),ct,2500); }
            catch (Exception) when (!ct.IsCancellationRequested) { }
        }
        ct.ThrowIfCancellationRequested();
        return new(list,selected,Readings.Parse(phone,pc),UsbReady: usbReady && !reconnect);
    }
}

// Raw process text never goes to disk. Keep just the latest error for display.
sealed class Capture(string title, bool demo) : IDisposable
{
    readonly object sync = new();
    StreamWriter? log = demo ? null : Storage.OpenLog(title);
    Stats stats = new();
    string? error;
    public Stats Current { get { lock(sync) return stats; } }
    public string? Error { get { lock(sync) return error; } }
    public bool Saved => demo || log!=null;

    public void Receive(object sender, DataReceivedEventArgs args)
    {
        if (args.Data is not string line) return;
        lock(sync) {
            var next = stats.Add(line);
            if (next != stats) {
                stats=next;
                Write($"{DateTime.UtcNow:HH:mm:ss}  {stats.Line}      {stats.Packets} packets");
            }
            if (Regex.IsMatch(line, @"(?i)\b(error|fatal|failed|disconnected)\b")) {
                var msg = Regex.Replace(line, @"^.*?(?:ERROR|FATAL):\s*", "");
                msg=Regex.Replace(msg, @"(?i)(?:[A-Z]:\\|\\\\).*|[^\s]*[@:][^\s]+|\b\S*(?:\.\d+){3}\S*|\b(?=\w*\d)\w{7,}\b", "…");
                error=msg[..Math.Min(165,msg.Length)];
            }
        }
    }
    public void Add(Readings health) => Write($"{DateTime.UtcNow:HH:mm:ss}  {health.Line}");
    public void Write(string text)
    {
        lock(sync) {
            try { log?.WriteLine(text); }
            catch (IOException) { Dispose(); }
        }
    }
    public void Dispose()
    {
        lock(sync) {
            try { log?.Dispose(); } catch (IOException) { }
            log=null;
        }
    }
}
