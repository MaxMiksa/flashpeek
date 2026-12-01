using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Collections.Generic;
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

    internal static string Read(FileStream source, string path, Func<bool> current, out PreviewOverview.Summary summary,
        int archiveRows = PreviewOverview.RowLimit)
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

        return List(path, current, false, out summary, archiveRows);
    }

    internal static string List(string path, Func<bool> current, bool tarFamily, out PreviewOverview.Summary summary,
        int archiveRows = PreviewOverview.RowLimit, int prefixRows = PreviewOverview.RowLimit)
    {
        summary = null;
        string system = Environment.SystemDirectory;
        string tar = Path.Combine(system, "tar.exe");
        if (!File.Exists(tar)) return "archive-unavailable";
        if (!current()) throw new TimeoutException();
        // The caller holds the validated local file open without write/delete sharing. Never use
        // a shell, inherited stdin, PATH lookup, archive names as arguments, or an extraction mode.
        var start = TarStart(tar, "--numeric-owner -tvf \"" + path + "\"");
        var clock = Stopwatch.StartNew();
        int milliseconds = tarFamily ? 2500 : 900;
        Func<bool> withinBudget = () => current() && clock.ElapsedMilliseconds < milliseconds;
        int linePrefix = tarFamily && prefixRows < PreviewOverview.CatalogEntryLimit ? prefixRows + 1 : 0;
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
                        var output = Drain(process.StandardOutput.BaseStream, OutputLimit, true, linePrefix);
                        var errors = Drain(process.StandardError.BaseStream, ErrorLimit, false);
                        while (!process.HasExited || !output.IsCompleted || !errors.IsCompleted)
                        {
                            if (!withinBudget()) throw new TimeoutException();
                            if (output.IsFaulted) output.GetAwaiter().GetResult();
                            if (errors.IsFaulted) errors.GetAwaiter().GetResult();
                            if (linePrefix != 0 && output.Status == TaskStatus.RanToCompletion &&
                                HasCatalogPrefix(output.Result, linePrefix)) break;
                            if (process.HasExited) System.Threading.Thread.Sleep(5);
                            else process.WaitForExit(10);
                        }
                        string listing = output.GetAwaiter().GetResult();
                        if (linePrefix != 0 && HasCatalogPrefix(listing, linePrefix))
                        {
                            summary = ParseListing(listing, withinBudget, archiveRows);
                            summary.truncated = true;
                            summary.ForwardPrefix = true;
                            return null;
                        }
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
                        summary = ParseListing(listing, withinBudget, archiveRows);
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

    private static bool HasCatalogPrefix(string listing, int linePrefix)
    {
        int lines = 0;
        foreach (char c in listing)
            if (c == '\n' && ++lines == linePrefix) return true;
        return false;
    }

    private static ProcessStartInfo TarStart(string tar, string arguments)
    {
        var system = Environment.SystemDirectory;
        var start = new ProcessStartInfo(tar, arguments) {
            WorkingDirectory = system, UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true
        };
        start.EnvironmentVariables["PATH"] = system;
        return start;
    }

    internal static PreviewOverview.Summary ParseListing(string listing, Func<bool> current,
        int archiveRows = PreviewOverview.RowLimit)
    {
        var result = new PreviewOverview.Summary("7z", archiveRows);
        var unique = new Dictionary<string, PreviewOverview.Row>(StringComparer.Ordinal);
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
            string name = match.Groups["name"].Value;
            var row = new PreviewOverview.Row { directory = mode == 'd', name = PreviewOverview.DisplayName(name), size = size };
            var normalized = name;
            while (normalized.StartsWith("./", StringComparison.Ordinal)) normalized = normalized.Substring(2);
            int link = normalized.IndexOf(mode == 'l' ? " -> " : " link to ", StringComparison.Ordinal);
            if (link >= 0) normalized = normalized.Substring(0, link);
            normalized = normalized.TrimEnd('/');
            PreviewOverview.Row previous;
            if (unique.TryGetValue(normalized, out previous)) previous.Selector = null;
            else
            {
                unique.Add(normalized, row);
                if (mode == '-' && link < 0 && size <= PreviewRequest.ArchiveEntryLimit &&
                    name.IndexOfAny(new[] { '*', '?', '[', ']', '\\' }) < 0 && PreviewRequest.SafeEntryName(normalized))
                    row.Selector = name;
            }
            result.AddArchive(row);
        }
        return result;
    }

    private static async Task<string> Drain(Stream pipe, int byteLimit, bool listing, int linePrefix = 0)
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
                            if (lines == linePrefix)
                            {
                                data.Write(chunk, 0, i + 1);
                                return Encoding.Default.GetString(data.GetBuffer(), 0, (int)data.Length);
                            }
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

    internal static bool Extract(string path, string selector, Stream destination, long size, Func<bool> current)
    {
        var tar = Path.Combine(Environment.SystemDirectory, "tar.exe");
        if (!File.Exists(tar)) return false;
        // -O forces stdout, never a filesystem extraction. Only immutable catalog
        // selectors may enter this path; the viewer never supplies a filename.
        return StreamEntry(TarStart(tar, "-xOf \"" + path + "\" -- \"" + selector + "\""), destination, size, true, current);
    }

    internal static bool ExtractRaw(string worker, string path, string format, Stream destination, Func<bool> current)
    {
        if (worker == null || !File.Exists(worker)) return false;
        return StreamEntry(TarStart(worker, "archive-raw \"" + path + "\" " + format),
            destination, PreviewRequest.ArchiveEntryLimit, false, current);
    }

    private static bool StreamEntry(ProcessStartInfo start, Stream destination, long limit, bool exact, Func<bool> current)
    {
        using (var job = MakeJob())
        using (var process = job == null ? null : Process.Start(start))
        {
            if (process == null) return false;
            Task<bool> output = null;
            try
            {
                if (!AssignProcessToJobObject(job, process.Handle) && !process.HasExited) return false;
                process.StandardInput.Close();
                var clock = Stopwatch.StartNew();
                var errors = Drain(process.StandardError.BaseStream, ErrorLimit, false);
                output = CopyEntry(process.StandardOutput.BaseStream, destination, limit, exact, current);
                while (!process.HasExited || !output.IsCompleted || !errors.IsCompleted)
                {
                    if (!current() || clock.ElapsedMilliseconds >= 3500) throw new TimeoutException();
                    if (output.IsCompleted && !output.GetAwaiter().GetResult()) return false;
                    if (errors.IsFaulted) errors.GetAwaiter().GetResult();
                    if (process.HasExited) System.Threading.Thread.Sleep(5);
                    else process.WaitForExit(10);
                }
                return process.ExitCode == 0 && output.GetAwaiter().GetResult() && errors.GetAwaiter().GetResult().Length == 0;
            }
            finally
            {
                if (!process.HasExited)
                {
                    try { process.Kill(); }
                    catch (InvalidOperationException) { }
                }
                if (output != null)
                {
                    process.StandardOutput.BaseStream.Dispose();
                    try { output.GetAwaiter().GetResult(); }
                    catch (IOException) { }
                    catch (ObjectDisposedException) { }
                }
            }
        }
    }

    private static async Task<bool> CopyEntry(Stream input, Stream destination, long size, bool exact, Func<bool> current)
    {
        var buffer = new byte[65536];
        int count;
        while ((count = await input.ReadAsync(buffer, 0, buffer.Length).ConfigureAwait(false)) > 0)
        {
            if (count > size || !current()) return false;
            destination.Write(buffer, 0, count);
            size -= count;
        }
        return !exact || size == 0;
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
