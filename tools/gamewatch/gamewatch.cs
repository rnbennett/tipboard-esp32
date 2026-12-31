// Publishes ON/OFF to an MQTT topic depending on whether a listed game is running.
//
// It reads only the names in the Windows process list. It never opens, reads or
// hooks a game process, so anti-cheat has nothing to object to.
//
// Usage: gamewatch.exe <broker-host> [port] [topic]
// Game names (without .exe) are read from games.txt next to the program, one per line.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

static class GameWatch
{
    const int PollMs = 10000;
    const int HeartbeatPolls = 6;   // repeat the state every minute so a dead PC can be noticed
    const int OffPolls = 3;         // must be gone for 30 s, so a game restart does not flicker

    [DllImport("kernel32.dll")]
    static extern bool SetProcessWorkingSetSize(IntPtr process, IntPtr min, IntPtr max);

    static int Main(string[] args)
    {
        if (args.Length < 1) return 2;
        string host = args[0];
        int port = args.Length > 1 ? int.Parse(args[1]) : 1883;
        string topic = args.Length > 2 ? args[2] : "tipboard/in_game";

        bool first;
        using (new Mutex(true, "tipboard-gamewatch-" + topic.Replace('/', '-'), out first))
        {
            if (!first) return 0;
            string list = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "games.txt");
            bool playing = false, sent = false;
            int missing = 0, sinceSend = 0;
            while (true)
            {
                bool found = AnyRunning(ReadGames(list));
                missing = found ? 0 : missing + 1;
                bool now = found || (playing && missing < OffPolls);
                if (now != playing || !sent || ++sinceSend >= HeartbeatPolls)
                {
                    playing = now;
                    sent = Publish(host, port, topic, playing ? "ON" : "OFF");
                    sinceSend = 0;
                    SetProcessWorkingSetSize(Process.GetCurrentProcess().Handle, (IntPtr)(-1), (IntPtr)(-1));
                }
                Thread.Sleep(PollMs);
            }
        }
    }

    static HashSet<string> ReadGames(string path)
    {
        var games = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            foreach (string line in File.ReadAllLines(path))
            {
                string name = line.Trim();
                if (name.Length > 0 && name[0] != '#') games.Add(name);
            }
        }
        catch (IOException) { }
        return games;
    }

    static bool AnyRunning(HashSet<string> games)
    {
        bool found = false;
        foreach (Process p in Process.GetProcesses())
        {
            try { if (games.Contains(p.ProcessName)) found = true; }
            catch (InvalidOperationException) { }   // exited while we were looking
            p.Dispose();
        }
        return found;
    }

    // One short MQTT 3.1.1 session: CONNECT, CONNACK, PUBLISH (QoS 0), DISCONNECT.
    static bool Publish(string host, int port, string topic, string payload)
    {
        try
        {
            using (var tcp = new TcpClient())
            {
                if (!tcp.ConnectAsync(host, port).Wait(5000)) return false;
                NetworkStream s = tcp.GetStream();
                s.ReadTimeout = s.WriteTimeout = 5000;

                var body = new List<byte>();
                AddString(body, "MQTT");
                body.AddRange(new byte[] { 4, 2, 0, 30 });  // v3.1.1, clean session, keepalive 30 s
                AddString(body, "gamewatch-" + Process.GetCurrentProcess().Id);
                Send(s, 0x10, body);

                var ack = new byte[4];
                for (int got = 0; got < 4; )
                {
                    int n = s.Read(ack, got, 4 - got);
                    if (n <= 0) return false;
                    got += n;
                }
                if (ack[0] != 0x20 || ack[3] != 0) return false;

                body.Clear();
                AddString(body, topic);
                body.AddRange(Encoding.UTF8.GetBytes(payload));
                Send(s, 0x30, body);
                Send(s, 0xE0, new List<byte>());
                return true;
            }
        }
        catch (Exception e)
        {
            if (e is IOException || e is SocketException || e is AggregateException) return false;
            throw;
        }
    }

    static void AddString(List<byte> to, string text)
    {
        byte[] b = Encoding.UTF8.GetBytes(text);
        to.Add((byte)(b.Length >> 8));
        to.Add((byte)b.Length);
        to.AddRange(b);
    }

    static void Send(NetworkStream s, byte type, List<byte> body)
    {
        // Every packet here is far below 128 bytes, so the length fits in one byte.
        if (body.Count > 127) throw new ArgumentException("MQTT packet too long");
        var packet = new List<byte> { type, (byte)body.Count };
        packet.AddRange(body);
        s.Write(packet.ToArray(), 0, packet.Count);
    }
}
