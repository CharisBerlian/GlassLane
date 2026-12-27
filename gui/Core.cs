using System.Globalization;
using System.Text.RegularExpressions;

namespace GlassLane;

enum Mode { Wifi, Usb }
enum Phase { Idle, Connecting, Live, Stopping, Error }
enum Signal { Play, Found, Stop, Done, Failed }
sealed class Session
{
    public Phase State { get; private set; }
    public void Reset() { if (!Busy) State=Phase.Idle; }
    public bool Busy => State is Phase.Live or Phase.Connecting or Phase.Stopping;

    public bool Send(Signal signal)
    {
        var next = (State, signal) switch {
            (Phase.Idle or Phase.Error, Signal.Play) => Phase.Connecting,
            (Phase.Connecting, Signal.Found) => Phase.Live,
            (Phase.Connecting or Phase.Live, Signal.Stop) => Phase.Stopping,
            (Phase.Stopping or Phase.Live, Signal.Done) => Phase.Idle,
            (Phase.Connecting or Phase.Live or Phase.Stopping, Signal.Failed) => Phase.Error,
            _ => State
        };
        if (next == State) return false;
        State = next;
        return true;
    }
}

sealed record Profile(int Buffer, int Quality)
{
    public string Line => $"{Quality} Mbps, {Buffer} ms buffer";
}
sealed class Settings
{
    public Mode Mode { get; set; }
    public Profile[] Profiles { get; set; } = [new(50,12), new(0,8)];
    public Profile Current => Profiles[(int)Mode];
    public string Monitor { get; set; } = "";
    public string Folder { get; set; } = "";
    public string PreferredNetwork { get; set; } = "";
    public string LastWifi { get; set; } = "";
    public bool Both { get; set; }
    public bool Full { get; set; }
    public bool Stats { get; set; } = true;
    public bool Bar { get; set; } = true; // always shown during play
    public bool Clean { get; set; } // a separate window with only the picture
    public Placement? Window { get; set; }

    // Streaming used to be a third mode: a separate window over USB
    public Settings Upgrade()
    {
        if ((int)Mode==2) { Mode=Mode.Usb; Clean=true; }
        if (Profiles is {Length:3}) Profiles=Profiles[..2];
        return this;
    }
    public bool Valid() => Enum.IsDefined(Mode) && Profiles is {Length:2}
        && Profiles.All(x => x is { Buffer:0 or 15 or 30 or 50 or 80, Quality:5 or 8 or 12 })
        && Monitor != null && Folder != null && PreferredNetwork != null && LastWifi != null;

    public List<string> Arguments(string? serial, int x, int y)
    {
        bool wifi = Mode == Mode.Wifi;
        List<string> a = serial is null ? [wifi ? "-e" : "-d"] : ["-s", serial];
        if (wifi) a.AddRange(["--direct-udp", "--direct-udp-priority=low", "--direct-udp-resend", "--print-udp-stats",
                               "--limit-video-bit-rate"]);
        a.AddRange(["-m", Clean && !wifi ? "1920" : "1600", "-b", $"{Current.Quality}M",
            "--max-fps=120", $"--video-buffer={Current.Buffer}", wifi ? "--audio-codec=opus" : "--audio-codec=raw",
            "--no-mouse-hover", "--video-codec=h264",
            // Do not request a constant bitrate: some encoders then send even more data.
            // Over Wi-Fi, --limit-video-bit-rate keeps the actual bitrate below the quality.
            "--video-codec-options=repeat-previous-frame-after:long=1000000",
            "--render-driver=direct3d11", "--print-fps", $"--window-x={x}", $"--window-y={y}"]);
        if (wifi) a.AddRange(["--audio-bit-rate=128K", "--audio-buffer=50"]);
        if (Both) a.AddRange(["--audio-source=playback", "--audio-dup"]);
        if (Clean) {
            // A normal window: Windows adds the title bar and makes it resizable
            a.Add("--window-title=GlassLane Clean Window");
            if (Full) a.Add("--fullscreen");
        } else {
            // SDL never sees the embedded window as focused, so it sends key events but no
            // text events. Raw key events make numbers and symbols work without them.
            a.AddRange(["--window-title=GlassLane Picture", "--window-borderless",
                        "--no-window-aspect-ratio-lock", "--render-fit=letterbox", "--raw-key-events"]);
        }
        return a;
    }
}

record Placement(string Display, int X, int Y, int Width, int Height);
record Display(string Id, int X, int Y, int Width, int Height, int Rate, double Scale,
               int Left, int Top, int Right, int Bottom)
{
    public static Display Choose(List<Display> all, string monitor, Placement? last) =>
        all.Find(d => d.Id == (monitor.Length > 0 ? monitor : last?.Display))
        ?? all.MaxBy(d => d.Rate)!;

    public Placement Fit(Placement? p)
    {
        int w = Math.Min(Width, Math.Max((int)(800*Scale), p?.Width ?? (int)(1160*Scale)));
        int h = Math.Min(Height, Math.Max((int)(520*Scale), p?.Height ?? (int)(690*Scale)));
        return new(Id, Math.Clamp(p?.X ?? X+(Width-w)/2, X, X+Width-w),
                   Math.Clamp(p?.Y ?? Y+(Height-h)/2, Y, Y+Height-h), w, h);
    }
}

record Device(string Id, string Name, string State, bool Wifi)
{
    public bool Online => State == "device";
    public static List<Device> Parse(string output)
    {
        var devices = new List<Device>();
        foreach (var line in output.Split('\n')) {
            var m = Regex.Match(line.Trim(), @"^(\S+)\s+(device|offline|unauthorized|recovery|bootloader)\b(.*)");
            if (!m.Success) continue;
            string id = m.Groups[1].Value;
            string name = Regex.Match(m.Groups[3].Value, @"\bmodel:(\S+)").Groups[1].Value.Replace('_',' ');
            devices.Add(new(id, name.Length > 0 ? name : "Android phone", m.Groups[2].Value,
                id.Contains(':') || id.Contains("_adb-tls-connect") || id.StartsWith("emulator-")));
        }
        return devices;
    }
    // From "ip -f inet addr show wlan0"
    public static string? WifiIp(string output)
    {
        var m = Regex.Match(output, @"\binet (\d{1,3}(?:\.\d{1,3}){3})/");
        return m.Success && System.Net.IPAddress.TryParse(m.Groups[1].Value, out var ip)
            && !System.Net.IPAddress.IsLoopback(ip) ? ip.ToString() : null;
    }
    public static bool Address(string s)
    {
        if (string.IsNullOrEmpty(s) || s.StartsWith('-')) return false;
        if (Regex.IsMatch(s, @"^[\w.-]+_adb-tls-connect\._tcp\.?$")) return true;
        var m=Regex.Match(s, @"^(?:[\w.-]+|\[[a-fA-F0-9:]+\]):(\d{1,5})$");
        return m.Success && ushort.TryParse(m.Groups[1].Value,out var port) && port!=0;
    }
}

record Readings(int? Battery = null, double? Temp = null, int? Signal = null, string? Band = null)
{
    public static Readings Parse(string phone, string pc)
    {
        int? Number(string pattern) => int.TryParse(Regex.Match(phone, pattern, RegexOptions.IgnoreCase)
            .Groups[1].Value, out var value) ? value : null;
        var signal = Number(@"\bRSSI[:= ]+\s*(-?\d+)");
        var band = Regex.Match(pc, @"(?im)^\s*[^:\n]+:\s*(2[.,]4|5|6)\s*GHz\b").Groups[1].Value;
        if (band == "" && int.TryParse(Regex.Match(pc, @"(?im)^\s*Channel\s*:\s*(\d+)").Groups[1].Value, out int channel))
            band = channel is >=1 and <=14 ? "2.4" : channel is >=36 and <=177 ? "5" : "";
        return new(Number(@"\blevel:\s*(\d+)"), Number(@"\btemperature:\s*(-?\d+)") / 10d,
            signal is >= -126 and < 0 ? signal : null, band.Length > 0 ? band.Replace(',','.') : null);
    }
    public string Line => string.Create(CultureInfo.InvariantCulture,
        $"phone signal {Signal?.ToString() ?? "—"} dBm, PC Wi-Fi {Band ?? "—"} GHz, phone {Temp?.ToString("0.#",CultureInfo.InvariantCulture) ?? "—"} °C, battery {Battery?.ToString() ?? "—"}%");
    public IEnumerable<string> Warnings(bool preferred, bool wifi)
    {
        if (wifi && Signal < -70) yield return "Phone signal is weak, move closer to the router.";
        if (wifi && preferred && Band == "5") yield return "PC is on 5 GHz. Switch to your preferred 2.4 GHz network.";
        if (Temp >= 42) yield return "Phone is hot. Let it cool down.";
        if (Battery < 20) yield return "Battery is low. Plug in your phone.";
    }
}

record Stats(int? Fps = null, long Packets = 0, long Lost = 0, long Recovered = 0, long Freezes = 0)
{
    public string Loss => Packets == 0 ? "—" : (100d*Lost/Packets).ToString("0.##", CultureInfo.InvariantCulture)+"%";
    public string Frozen => Packets == 0 ? "—" : Freezes.ToString();
    public string Line => $"{Fps?.ToString() ?? "—"} fps      {Loss} loss      {(Packets==0 ? "—" : Recovered)} recovered      {Frozen} freezes";
    public string Summary(TimeSpan elapsed, int quality) => $"You played {(int)elapsed.TotalMinutes}:{elapsed.Seconds:00} at {quality} Mbps"+
        (Packets==0 ? "." : $", with {Freezes} {(Freezes==1 ? "freeze" : "freezes")} and {Loss} loss.");
    public Stats Add(string line)
    {
        var fps = Regex.Match(line, @"\b(\d+) fps\b");
        if (int.TryParse(fps.Groups[1].Value, out int rate)) return this with { Fps = rate };
        var m = Regex.Match(line, @"UDP video( total)?: (\d+) packets, (\d+) lost \([^)]+\), (\d+) recovered; \d+ frames lost, (\d+) freezes");
        if (!m.Success) return this;
        var prior = m.Groups[1].Success ? new Stats(Fps) : this;
        long N(int i) => long.TryParse(m.Groups[i].Value, out long v) ? v : 0;
        return new(Fps,prior.Packets+N(2),prior.Lost+N(3),prior.Recovered+N(4),prior.Freezes+N(5));
    }
}
