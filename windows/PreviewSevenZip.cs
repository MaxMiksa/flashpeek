using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;

internal static class PreviewSevenZip
{
    private const int LineLimit = 16 * 1024, OutputLimit = 4 * 1024 * 1024, ErrorLimit = 16 * 1024;
    // bsdtar's ls-like listing uses a localized month, and may print a year instead of a time.
    private static readonly Regex Entry = new Regex(
        @"^(?<mode>[-dlcbps?])[rwxstST-]{9}[+@.]? +[0-9]+ +-?[0-9]+ +-?[0-9]+ +(?<size>[0-9]+|[0-9]+,[0-9]+) +(?:(?:\S+(?: [^\d\s]\S*)* +[0-9]{1,2}|[0-9]{1,2} +\S+(?: [^\d\s]\S*)*) +(?:[0-9]{1,2}:[0-9]{2}|[0-9]{4,5})|-- -- ----) (?<name>.+)$",
        RegexOptions.CultureInvariant, TimeSpan.FromMilliseconds(30));

    internal static string Read(FileStream source, string path, Func<bool> current, out PreviewOverview.Summary summary)
    {
        summary = null;
        var header = new byte[32];
        byte[] signature = { 0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c };
        if (PreviewRequest.Read(source, header) != header.Length) throw new InvalidDataException();
        for (int i = 0; i < signature.Length; i++)
            if (header[i] != signature[i]) throw new InvalidDataException();
        if (header[6] != 0) return "archive-unavailable";
        if (PreviewOverview.Crc(header, 12, 20) != BitConverter.ToUInt32(header, 8)) throw new InvalidDataException();
        ulong remaining = (ulong)(source.Length - header.Length), offset = BitConverter.ToUInt64(header, 12),
            bytes = BitConverter.ToUInt64(header, 20);
        if (offset > remaining || bytes > remaining - offset) throw new InvalidDataException();
        if (bytes > OutputLimit) return "archive-limit";
        source.Position = header.Length + (long)offset;
        var catalog = new byte[(int)bytes];
        if (PreviewRequest.Read(source, catalog) != catalog.Length ||
            PreviewOverview.Crc(catalog, 0, catalog.Length) != BitConverter.ToUInt32(header, 28)) throw new InvalidDataException();

        string system = Environment.SystemDirectory;
        string tar = Path.Combine(system, "tar.exe");
        if (!File.Exists(tar)) return "archive-unavailable";
        if (!current()) throw new TimeoutException();
        // The caller holds the validated local file open without write/delete sharing. Never use
        // a shell, inherited stdin, PATH lookup, archive names as arguments, or an extraction mode.
        var start = new ProcessStartInfo(tar, "-tvf \"" + path + "\"") {
            WorkingDirectory = system, UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true
        };
        start.EnvironmentVariables["PATH"] = system;
        var clock = Stopwatch.StartNew();
        try
        {
            using (var job = MakeJob())
            {
                if (job == null) return "archive-unavailable";
                using (var process = Process.Start(start))
                {
                    if (process == null) return "archive-unavailable";
                    try
                    {
                        if (!AssignProcessToJobObject(job, process.Handle) && !process.HasExited)
                            return "archive-unavailable";
                        process.StandardInput.Close();
                        var output = Drain(process.StandardOutput.BaseStream, OutputLimit, true);
                        var errors = Drain(process.StandardError.BaseStream, ErrorLimit, false);
                        while (!process.HasExited || !output.IsCompleted || !errors.IsCompleted)
                        {
                            if (!current() || clock.ElapsedMilliseconds >= 900) throw new TimeoutException();
                            if (output.IsFaulted) output.GetAwaiter().GetResult();
                            if (errors.IsFaulted) errors.GetAwaiter().GetResult();
                            if (process.HasExited) System.Threading.Thread.Sleep(5);
                            else process.WaitForExit(10);
                        }
                        string listing = output.GetAwaiter().GetResult();
                        string diagnostic = errors.GetAwaiter().GetResult();
                        if (process.ExitCode != 0)
                        {
                            if (diagnostic.IndexOf("encrypted", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                diagnostic.IndexOf("passphrase", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                diagnostic.IndexOf("password", StringComparison.OrdinalIgnoreCase) >= 0) return "archive-encrypted";
                            if (diagnostic.IndexOf("unsupported", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                diagnostic.IndexOf("not supported", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                diagnostic.IndexOf("unrecognized archive format", StringComparison.OrdinalIgnoreCase) >= 0)
                                return "archive-unavailable";
                            return "invalid-archive";
                        }
                        summary = ParseListing(listing, () => current() && clock.ElapsedMilliseconds < 900);
                        return null;
                    }
                    finally
                    {
                        try { if (!process.HasExited) process.Kill(); }
                        catch (InvalidOperationException) { }
                        catch (System.ComponentModel.Win32Exception) { }
                    }
                }
            }
        }
        catch (System.ComponentModel.Win32Exception) { return "archive-unavailable"; }
        catch (RegexMatchTimeoutException) { return "archive-limit"; }
    }

    internal static PreviewOverview.Summary ParseListing(string listing, Func<bool> current)
    {
        var result = new PreviewOverview.Summary("7z");
        using (var reader = new StringReader(listing))
        for (string line; (line = reader.ReadLine()) != null;)
        {
            if (!current()) throw new TimeoutException();
            if (result.total == PreviewOverview.CatalogEntryLimit || line.Length > LineLimit) throw new NotSupportedException();
            var match = Entry.Match(line);
            if (!match.Success) throw new InvalidDataException();
            char mode = match.Groups["mode"].Value[0];
            long size = 0;
            if (mode != 'b' && mode != 'c' && !Int64.TryParse(match.Groups["size"].Value,
                NumberStyles.None, CultureInfo.InvariantCulture, out size)) throw new InvalidDataException();
            result.AddArchive(new PreviewOverview.Row { directory = mode == 'd',
                name = PreviewOverview.DisplayName(match.Groups["name"].Value), size = size });
        }
        return result;
    }

    private static async Task<string> Drain(Stream pipe, int byteLimit, bool listing)
    {
        using (var data = new MemoryStream())
        {
            var chunk = new byte[4096];
            int count, lines = 0, width = 0;
            while ((count = await pipe.ReadAsync(chunk, 0, chunk.Length).ConfigureAwait(false)) != 0)
            {
                if (count > byteLimit - data.Length) throw new NotSupportedException();
                if (listing)
                {
                    for (int i = 0; i < count; i++)
                    {
                        if (chunk[i] == '\n')
                        {
                            if (++lines > PreviewOverview.CatalogEntryLimit) throw new NotSupportedException();
                            width = 0;
                        }
                        else if (++width > LineLimit) throw new NotSupportedException();
                    }
                }
                data.Write(chunk, 0, count);
            }
            // Windows bsdtar emits its listing in the system ANSI code page.
            return Encoding.Default.GetString(data.GetBuffer(), 0, (int)data.Length);
        }
    }

    private static SafeFileHandle MakeJob()
    {
        var job = CreateJobObject(IntPtr.Zero, IntPtr.Zero);
        if (!job.IsInvalid)
        {
            var caps = new JobLimits { Flags = 0x2000 | 0x100 | 0x8, Processes = 1,
                ProcessMemory = new UIntPtr(256u * 1024 * 1024) };
            if (SetInformationJobObject(job, 9, ref caps, Marshal.SizeOf(typeof(JobLimits)))) return job;
        }
        job.Dispose();
        return null;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct JobLimits
    {
        public long ProcessTime, JobTime;
        public uint Flags;
        public UIntPtr MinWorkingSet, MaxWorkingSet;
        public uint Processes;
        public UIntPtr Affinity;
        public uint Priority, Scheduling;
        public ulong ReadOperations, WriteOperations, OtherOperations, ReadBytes, WriteBytes, OtherBytes;
        public UIntPtr ProcessMemory, JobMemory, PeakProcessMemory, PeakJobMemory;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern SafeFileHandle CreateJobObject(IntPtr attributes, IntPtr name);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetInformationJobObject(SafeFileHandle job, int infoClass, ref JobLimits limits, int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AssignProcessToJobObject(SafeFileHandle job, IntPtr process);
}
