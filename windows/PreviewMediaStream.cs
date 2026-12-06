using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Text;
using System.Threading;

// Borrows an already validated media file. The caller retains ownership
// and lends its cursor until Dispose returns (final position unspecified).
// No path is ever reopened.
internal sealed class PreviewMediaStream : IDisposable
{
    private const int MaxClients = 4, MaxHeaders = 16384, HeaderTimeout = 5000;
    private readonly FileStream source;
    private readonly SafeFileHandle sourceHandle;
    private readonly long change;
    private sealed class SourceVersion { internal long Change; }
    private static readonly ConditionalWeakTable<FileStream, SourceVersion> versions =
        new ConditionalWeakTable<FileStream, SourceVersion>();

    internal static void BindVersion(FileStream source, long change)
    {
        versions.Add(source, new SourceVersion { Change = change });
    }

    [DllImport("kernel32.dll")]
    private static extern SafeFileHandle ReOpenFile(SafeFileHandle source, uint access, FileShare share, uint flags);

    private bool Unchanged()
    {
        return change == 0 || (source.Length == length && PreviewImages.ChangeTime(source) == change);
    }
    private readonly long length;
    private readonly string mime, path, authority;
    private readonly Socket listener;
    private readonly Thread acceptor;
    private readonly object state = new object(), cursor = new object();
    private readonly Dictionary<Socket, Thread> clients = new Dictionary<Socket, Thread>();
    private volatile bool stopping;

    public string Url { get; private set; }

    public PreviewMediaStream(FileStream source, string extension)
    {
        if (source == null) throw new ArgumentNullException("source");
        if (!source.CanRead || !source.CanSeek) throw new ArgumentException("Expected a seekable readable file.", "source");
        if (extension == null) throw new ArgumentNullException("extension");
        if (extension.StartsWith(".", StringComparison.Ordinal)) extension = extension.Substring(1);
        extension = extension.ToLowerInvariant();
        mime = MediaType(extension);
        this.source = source;
        length = source.Length;
        SourceVersion version;
        if (versions.TryGetValue(source, out version))
        {
            change = version.Change;
            sourceHandle = source.SafeFileHandle;
        }
        byte[] key = new byte[32];
        using (var rng = RandomNumberGenerator.Create()) rng.GetBytes(key);
        path = "/flashpeek-media/" + BitConverter.ToString(key).Replace("-", "").ToLowerInvariant() + "/media." + extension;

        listener = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp);
        try
        {
            listener.ExclusiveAddressUse = true;
            listener.Bind(new IPEndPoint(IPAddress.Loopback, 0));
            listener.Listen(MaxClients);
            authority = "127.0.0.1:" + Number(((IPEndPoint)listener.LocalEndPoint).Port);
            Url = "http://" + authority + path;
            acceptor = new Thread(AcceptLoop) { IsBackground = true, Name = "Preview media listener" };
            acceptor.Start();
        }
        catch { listener.Close(); throw; }
    }

    private static string MediaType(string ext)
    {
        if (ext == "mp3") return "audio/mpeg";
        if (ext == "wav") return "audio/wav";
        if (ext == "m4a") return "audio/mp4";
        if (ext == "flac") return "audio/flac";
        if (ext == "ogg") return "audio/ogg";
        if (ext == "aac") return "audio/aac";
        if (ext == "wma") return "audio/x-ms-wma";
        if (ext == "mp4" || ext == "m4v") return "video/mp4";
        if (ext == "mov") return "video/quicktime";
        if (ext == "webm") return "video/webm";
        if (ext == "mkv") return "video/x-matroska";
        throw new ArgumentException("Unsupported media extension.", "extension");
    }

    private void AcceptLoop()
    {
        while (!stopping)
        {
            Socket client;
            try { client = listener.Accept(); }
            catch (ObjectDisposedException) { return; }
            catch (SocketException) { if (!stopping) Thread.Sleep(50); continue; }
            lock (state)
            {
                if (!stopping && clients.Count < MaxClients)
                {
                    try
                    {
                        var worker = new Thread(ServeClient) { IsBackground = true, Name = "Preview media request" };
                        clients.Add(client, worker);
                        worker.Start(client);
                        continue;
                    }
                    catch (OutOfMemoryException) { clients.Remove(client); } // No thread/stack available.
                }
                client.Close(0);
            }
        }
    }

    private void ServeClient(object arg)
    {
        var client = (Socket)arg;
        try
        {
            if (stopping) return;
            client.SendTimeout = 10000;
            Serve(client);
        }
        catch (SocketException) { } // Timeout, disconnected peer or shutdown.
        catch (ObjectDisposedException) { }
        catch (IOException) { } // Never send a second response after a short/failed read.
        catch (UnauthorizedAccessException) { }
        finally
        {
            lock (state)
            {
                client.Close();
                clients.Remove(client);
            }
        }
    }

    public void Dispose()
    {
        Thread[] active;
        lock (state)
        {
            if (!stopping)
            {
                stopping = true;
                listener.Close(0);
                foreach (Socket client in clients.Keys) client.Close(0);
            }
            active = new Thread[clients.Count];
            clients.Values.CopyTo(active, 0);
        }
        acceptor.Join(); // Includes sockets accepted but not yet registered.
        // Socket closure interrupts network I/O. A synchronous local file read
        // already in progress must return from the OS; a timed join here would
        // let the caller dispose the borrowed file underneath that read.
        foreach (Thread worker in active) worker.Join();
    }

    // One bounded header block, no body, no keep-alive. The absolute deadline
    // is not renewed when a peer sends one more byte.
    private static string ReadHeaders(Socket client)
    {
        byte[] bytes = new byte[MaxHeaders];
        int used = 0;
        var clock = Stopwatch.StartNew();
        while (used < bytes.Length)
        {
            long remaining = HeaderTimeout - clock.ElapsedMilliseconds;
            if (remaining <= 0) return null;
            client.ReceiveTimeout = (int)remaining;
            int n = client.Receive(bytes, used, bytes.Length - used, SocketFlags.None);
            if (n == 0) return null;
            int end = used + n;
            for (int i = used; i < end; i++)
            {
                byte b = bytes[i];
                if (b > 126 || (b < 32 && b != 9 && b != 10 && b != 13)) return null;
                if ((b == 10 && (i == 0 || bytes[i - 1] != 13)) ||
                    (i > 0 && bytes[i - 1] == 13 && b != 10)) return null;
                if (i >= 3 && b == 10 && bytes[i - 2] == 10)
                    return Encoding.ASCII.GetString(bytes, 0, i - 3);
            }
            used = end;
        }
        return null;
    }

    private static bool Token(string s)
    {
        if (s.Length == 0) return false;
        foreach (char c in s)
            if (!(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9') &&
                "!#$%&'*+-.^_`|~".IndexOf(c) < 0) return false;
        return true;
    }

    private void Serve(Socket client)
    {
        string headers = ReadHeaders(client);
        if (headers == null) { Reject(client); return; }
        string[] lines = headers.Split(new string[] { "\r\n" }, StringSplitOptions.None);
        string[] request = lines[0].Split(' ');
        if (request.Length != 3 || !Token(request[0]) || request[1].Length == 0 ||
            (request[2] != "HTTP/1.1" && request[2] != "HTTP/1.0")) { Reject(client); return; }

        string host = null, range = null;
        bool hasLength = false, ifRange = false, head = request[0] == "HEAD";
        for (int i = 1; i < lines.Length; i++)
        {
            int colon = lines[i].IndexOf(':');
            if (colon <= 0) { Reject(client); return; }
            string name = lines[i].Substring(0, colon);
            if (!Token(name)) { Reject(client); return; }
            string value = lines[i].Substring(colon + 1).Trim(' ', '\t');
            switch (name.ToLowerInvariant())
            {
                case "host":
                    if (host != null) { Reject(client); return; }
                    host = value; break;
                case "range":
                    if (!head && range != null) { Reject(client); return; }
                    range = value; break;
                case "if-range": ifRange = true; break;
                case "content-length":
                    if (hasLength || value != "0") { Reject(client); return; }
                    hasLength = true; break;
                case "transfer-encoding": case "expect": Reject(client); return;
            }
        }
        if (host != authority) { Reject(client); return; }
        if (request[1] != path) { Reply(client, "404 Not Found", 0, null); return; }
        if (!head && request[0] != "GET")
        { Reply(client, "405 Method Not Allowed", 0, "Allow: GET, HEAD\r\n"); return; }

        // The lifetime handle allows writers and deletion. An authorized
        // response excludes writers, not unlink/rename. A writer already
        // active may not have updated the filesystem timestamps yet.
        using (var readGuard = change == 0 ? null :
            ReOpenFile(sourceHandle, 0x80000000, FileShare.Read | FileShare.Delete, 0))
        {
            bool unchanged;
            lock (cursor) unchanged = (readGuard == null || !readGuard.IsInvalid) && Unchanged();
            if (!unchanged) { Reply(client, "409 Conflict", 0, null); return; }
            ServeRange(client, head, range, ifRange);
        }
    }

    private void ServeRange(Socket client, bool head, string range, bool ifRange)
    {
        long first = 0, last = length - 1;
        // No validators are published, so If-Range cannot match. Unknown units
        // and multipart requests are ignored; HEAD describes the entire file.
        bool partial = !head && !ifRange && range != null &&
            range.StartsWith("bytes=", StringComparison.OrdinalIgnoreCase) && range.IndexOf(',') < 0;
        if (partial && !SingleRange(range.Substring(6), length, out first, out last))
        {
            Reply(client, "416 Range Not Satisfiable", 0, "Content-Range: bytes */" + Number(length) + "\r\n");
            return;
        }
        // A nonzero suffix of an empty file has no bytes to describe with 206.
        if (length == 0) partial = false;
        long count = last - first + 1;
        string extra = "Accept-Ranges: bytes\r\nContent-Type: " + mime + "\r\n";
        if (partial) extra += "Content-Range: bytes " + Number(first) + "-" + Number(last) + "/" + Number(length) + "\r\n";
        Reply(client, partial ? "206 Partial Content" : "200 OK", count, extra);
        if (head || count == 0) return;

        byte[] buffer = new byte[(int)Math.Min(65536L, count)];
        while (count > 0 && !stopping)
        {
            int n;
            lock (cursor)
            {
                if (stopping) return;
                if (source.Position != first) source.Position = first;
                n = source.Read(buffer, 0, (int)Math.Min(count, buffer.Length));
            }
            if (n == 0) return;
            Send(client, buffer, n); // Never hold the file cursor across network I/O.
            first += n;
            count -= n;
        }
    }

    private static bool SingleRange(string spec, long size, out long first, out long last)
    {
        first = 0;
        last = size - 1;
        int dash = spec.IndexOf('-');
        long end;
        if (dash == 0)
        {
            if (!Decimal(spec, 1, spec.Length, out end) || end == 0) return false;
            first = size - Math.Min(end, size);
            return true;
        }
        if (dash < 0 || !Decimal(spec, 0, dash, out first) || first >= size) return false;
        if (dash + 1 == spec.Length) return true;
        if (!Decimal(spec, dash + 1, spec.Length, out end) || end < first) return false;
        last = Math.Min(last, end);
        return true;
    }

    // Range numerals have no upper bound. Saturation preserves comparisons
    // against all valid offsets, including when the file size is Int64.MaxValue.
    private static bool Decimal(string s, int start, int end, out long value)
    {
        value = 0;
        for (int i = start; i < end; i++)
        {
            int digit = s[i] - '0';
            if (digit < 0 || digit > 9) return false;
            value = value > (long.MaxValue - digit) / 10 ? long.MaxValue : value * 10 + digit;
        }
        return start < end;
    }

    private static string Number(long n) { return n.ToString(CultureInfo.InvariantCulture); }
    private static void Reject(Socket client) { Reply(client, "400 Bad Request", 0, null); }

    private static void Reply(Socket client, string status, long count, string extra)
    {
        byte[] bytes = Encoding.ASCII.GetBytes("HTTP/1.1 " + status + "\r\nDate: " +
            DateTime.UtcNow.ToString("R", CultureInfo.InvariantCulture) + "\r\nContent-Length: " + Number(count) +
            "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n" + extra + "\r\n");
        Send(client, bytes, bytes.Length);
    }

    private static void Send(Socket client, byte[] bytes, int count)
    {
        int offset = 0;
        while (offset < count)
        {
            int n = client.Send(bytes, offset, count - offset, SocketFlags.None);
            if (n == 0) throw new IOException("Peer closed.");
            offset += n;
        }
    }
}
