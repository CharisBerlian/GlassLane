using GlassLane;

int passed=0;
void Check(bool test,string name)
{
    if (!test) throw new Exception(name);
    passed++;
}
var options=new Settings();
var argsWifi=options.Arguments(null,-20,12);
Check(argsWifi[0]=="-e" && argsWifi.Contains("--direct-udp") && argsWifi.Contains("--direct-udp-priority=low")
      && argsWifi.Contains("--print-udp-stats") && argsWifi.Contains("--direct-udp-resend"),"Wi-Fi transport");
Check(argsWifi.Contains("--audio-codec=opus") && argsWifi.Contains("--audio-buffer=50")
      && argsWifi.Contains("--audio-bit-rate=128K"),"Wi-Fi sound");
Check(argsWifi.Contains("--window-borderless") && argsWifi.Contains("--no-window-aspect-ratio-lock")
      && argsWifi.Contains("--render-fit=letterbox") && argsWifi.Contains("--window-x=-20"),"embedded window");
Check(argsWifi.Contains("--video-buffer=50") && argsWifi.Contains("1600") && argsWifi.Contains("12M"),"Wi-Fi profile");
Check(argsWifi.Contains("--limit-video-bit-rate"),"Wi-Fi limit");
options.Mode=Mode.Usb;
var usb=options.Arguments(null,0,0);
Check(usb[0]=="-d" && usb.Contains("--audio-codec=raw") && usb.Contains("--video-buffer=0")
      && !usb.Contains("--direct-udp") && !usb.Contains("--limit-video-bit-rate"),"USB profile");
options.Both=true;
options.Clean=true;
options.Full=true;
var stream=options.Arguments(null,0,0);
Check(stream[0]=="-d" && stream.Contains("1920") && stream.Contains("8M") && stream.Contains("--window-title=GlassLane Clean Window")
      && stream.Contains("--fullscreen") && !stream.Contains("--window-borderless"),"clean window over USB");
options.Mode=Mode.Wifi;
var cleanWifi=options.Arguments(null,0,0);
Check(cleanWifi.Contains("--direct-udp") && cleanWifi.Contains("--limit-video-bit-rate") && !cleanWifi.Contains("--window-borderless")
      && !cleanWifi.Contains("--no-window-aspect-ratio-lock"),"clean window over Wi-Fi");
options.Clean=false;
var old=new Settings { Mode=(Mode)2, Profiles=[new(80,8),new(0,8),new(0,12)] }.Upgrade();
Check(old.Valid() && old.Mode==Mode.Usb && old.Clean && old.Bar && old.Profiles[0]==new Profile(80,8),"settings from before the clean window");
Check(stream.Contains("--audio-source=playback") && stream.Contains("--audio-dup") && !argsWifi.Contains("--audio-dup"),"both sound targets");
Check(argsWifi.Contains("--raw-key-events") && !stream.Contains("--raw-key-events"),"embedded typing");
Check(new[]{argsWifi,usb,stream}.All(a=>a.Single(v=>v.StartsWith("--max-fps="))=="--max-fps=120"),"fixed FPS");
options.Mode=Mode.Wifi;
var token=Guid.NewGuid().ToString("N");
var explicitArgs=options.Arguments(token,0,0);
Check(explicitArgs[0]=="-s" && explicitArgs[1]==token && !explicitArgs.Contains("-e"),"one transport selector");
Check(options.Valid(),"default config");
options.Profiles[0]=new(17,5);
Check(!options.Valid(),"invalid settings");
var endpoint=token+":1234";
var devices=Device.Parse($"List of devices attached\r\n{token}\tdevice product:test model:Test_Phone transport_id:1\n{endpoint} offline\n{Guid.NewGuid()} unauthorized\n");
Check(devices.Count==3 && devices[0].Online && devices[0].Name=="Test Phone" && !devices[0].Wifi,"USB parse");
Check(devices[1].Wifi && !devices[1].Online && Device.Address(devices[1].Id),"offline Wi-Fi");
Check(!devices[2].Online && !Device.Address(token) && !Device.Address("-a:3"),"no reconnect for non-addresses");
Check(Device.Parse("List of devices attached\n\n").Count==0,"empty device list");
Check(Device.WifiIp("30: wlan0: <UP>\n    inet 10.1.2.34/24 brd 10.1.2.255 scope global wlan0")=="10.1.2.34"
      && Device.WifiIp("    inet 127.0.0.1/8 scope host lo")==null && Device.WifiIp("inet 999.1.1.1/24")==null && Device.WifiIp("")==null,"phone Wi-Fi address");
Check(!argsWifi.Concat(usb).Concat(stream).Any(a=>a.StartsWith("--video-encoder")),"no phone-specific encoder");
Check(Device.Address(token+"._adb-tls-connect._tcp") && !Device.Address(token+":65536"),"wireless debugging service and valid ports");
var health=Readings.Parse("  level: 19\r\n  temperature: 421\r\nWifiInfo: RSSI: -71, Link speed: 109","   Band : 5 GHz");
Check(health==new Readings(19,42.1,-71,"5"),"battery, signal and band");
Check(health.Warnings(true,true).Count()==4 && health.Warnings(false,true).Count()==3,"warnings");
Check(!new Readings(20,41.9,-70,"2.4").Warnings(true,true).Any(),"thresholds");
Check(new Readings(20,42,-70,"2.4").Warnings(true,true).Count()==1,"temperature threshold");
Check(Readings.Parse("RSSI: -127","Channel : 11")==new Readings(Band:"2.4"),"unknown phone signal");
Check(Readings.Parse("","")==new Readings(),"missing readings");
var stats=new Stats().Add("INFO: 116 fps (+2 frames skipped)");
Check(stats.Fps==116 && stats.Lost==0 && stats.Loss=="—","skips are local");
const string period="INFO: UDP video: 7990 packets, 183 lost (2.29%), 131 recovered; 3 frames lost, 2 freezes (max 419 ms, total 578 ms)";
stats=stats.Add(period);
Check(stats.Loss=="2.29%" && stats.Recovered==131 && stats.Freezes==2,"UDP interval");
var extra=stats.Add(period);
Check(extra.Freezes==4 && extra.Lost==366,"interval summation");
Check(extra.Add(period.Replace("video:","video total:"))==stats,"total replaces periods");
Check(stats.Add("INFO: unrelated")==stats && stats.Summary(TimeSpan.FromSeconds(125),8).Contains("2:05") && stats.Summary(TimeSpan.Zero,8).Contains("8 Mbps") && new Stats().Summary(TimeSpan.Zero,8)=="You played 0:00 at 8 Mbps.","summary");
Check(new Profile(50,8).Line=="8 Mbps, 50 ms buffer" && health.Line=="phone signal -71 dBm, PC Wi-Fi 5 GHz, phone 42.1 °C, battery 19%"
      && new Readings().Line=="phone signal — dBm, PC Wi-Fi — GHz, phone — °C, battery —%","log lines");
Display primary=new("A",0,0,1366,728,60,1,0,0,1366,768);
Display second=new("B",-2880,-1800,2880,1720,120,2,-2880,-1800,0,0);
List<Display> screens=[primary,second];
Check(Display.Choose(screens,"",null)==second,"fastest display");
Check(Display.Choose(screens,"A",null)==primary,"explicit display");
Check(Display.Choose(screens,"",primary.Fit(null))==primary,"restore last display");
var pos=second.Fit(new("",-5000,-20,4000,2000));
Check(pos.X==-2880 && pos.Y==-1800 && pos.Width==2880 && pos.Height==1720,"clamp negative work area");
Check(Display.Choose([primary],"B",pos)==primary && primary.Fit(pos).X==0,"unplugged display");
var state=new Session();
Check(!state.Send(Signal.Found) && state.Send(Signal.Play) && !state.Send(Signal.Play),"prevent duplicate launches");
Check(state.Send(Signal.Stop) && !state.Send(Signal.Found) && state.Send(Signal.Done) && !state.Busy,"cancel before first frame");
Check(state.Send(Signal.Play) && state.Send(Signal.Found) && state.Send(Signal.Failed) && state.State==Phase.Error,"unexpected exit");
Check(state.Send(Signal.Play) && state.Send(Signal.Found) && state.Send(Signal.Stop) && state.Send(Signal.Done),"retry and stop");
Console.WriteLine($"{passed} checks passed.");
