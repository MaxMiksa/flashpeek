using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Xml;

internal sealed partial class PreviewRequest
{
    private sealed class OfficePartSession
    {
        internal string Ext, Lane, Worker, LinkedPath;
        internal bool Zh;
        internal int Count;
        internal PreviewEdit.Version Version;
        internal PreviewOffice.CatalogItem[] Catalog;
        // Only the serial part worker touches these; never reuse the host's
        // foreground image cache across threads.
        internal PreviewImages Cache;
        internal List<PreviewImages.Lease> Visible;
    }
    private OfficePartSession officePart;

    private string ReadOfficeWindow(Stream input, string ext, bool zh, Func<bool> current,
        Dictionary<string, object> data, string worker, PreviewImages cache, WaitHandle[] signals,
        List<PreviewImages.Lease> leases, PreviewOffice.Window window)
    {
        var budget = new OfficeBudget();
        Func<bool> running = current;
        if (window != null && window.First)
        {
            // Explorer's focus probe crosses USER32. Poll at millisecond
            // granularity, not for every XML token of the checksum scan.
            // Worker admission and final publication still check directly.
            var clock = Stopwatch.StartNew();
            long next = 0;
            bool cancelled = false;
            running = () => {
                if (cancelled) return false;
                long now = clock.ElapsedMilliseconds;
                if (now < next) return true;
                if (!current()) { cancelled = true; return false; }
                next = now + 2;
                return true;
            };
        }
        bool complete = false;
        try
        {
            string status = PreviewOffice.Read(input, ext, zh, running, data,
                worker == null ? (Func<Stream, string, Func<bool>, object>)null :
                (source, mode, live) => !current() ? null :
                    StageOfficeImage(source, mode, worker, cache, live, signals, budget, leases),
                bytes => {
                    if (!current()) throw new TimeoutException();
                    var lease = cache.Stage(Path.GetDirectoryName(directory), "png", bytes, null);
                    leases.Add(lease);
                    return lease.Name;
                }, window);
            if (!current()) throw new TimeoutException();
            complete = status == null;
            return status;
        }
        finally
        {
            // An invalid tail/relationship can follow a valid image. A notice
            // must not retain that unpublished image until the window closes.
            if (!complete) { DisposeOfficeLeases(leases); leases.Clear(); }
        }
    }

    internal object RequestOfficePart(string operation, int index, Func<bool> current)
    {
        var s = officePart;
        if (s == null || operation != s.Lane || index < 1 ||
            (s.Ext == "xlsx" ? (index - 1) / 1024 + 1 : index) > s.Count ||
            current == null || !current() || !LiveSession()) return null;
        var leases = new List<PreviewImages.Lease>();
        try
        {
            string path;
            using (s.LinkedPath == null ? PreviewOverview.PinParents(Original) : null)
            using (var snapshot = OpenSnapshot(s.Version, s.LinkedPath, out path))
            {
                // Parse through the verified, write-denying handle, not a new
                // open by filename. Do not mix parts from a replaced document.
                var file = snapshot as FileStream ?? ((PreviewLinkedFile)snapshot).Stream;
                if (s.Cache == null) s.Cache = new PreviewImages(false);
                var data = new Dictionary<string, object>();
                var window = new PreviewOffice.Window(index, false) { Catalog = s.Catalog };
                if (ReadOfficeWindow(file, s.Ext, s.Zh, current, data, s.Worker, s.Cache, null, leases, window) != null ||
                    !current() || !LiveSession()) return null;
                var assets = new Dictionary<string, object>();
                foreach (string key in new[] { "officeImages", "officeSlides", "officeSheets" })
                    if (data.ContainsKey(key)) assets.Add(key, data[key]);
                // Selecting another part retires the offscreen view; the initial
                // snapshot owns its separate leases until the request closes.
                ReleaseOfficeAssets();
                s.Visible = leases;
                leases = null;
                return new { body = data["body"], assets, more = window.More };
            }
        }
        catch (XmlException) { return null; }
        catch (InvalidDataException) { return null; }
        catch (NotSupportedException) { return null; }
        catch (IOException) { return null; }
        catch (TimeoutException) { return null; }
        finally { DisposeOfficeLeases(leases); }
    }

    private static void DisposeOfficeLeases(List<PreviewImages.Lease> leases)
    {
        if (leases != null) foreach (var lease in leases) lease.Dispose();
    }

    internal void ReleaseOfficeAssets()
    {
        var s = officePart;
        if (s != null) { DisposeOfficeLeases(s.Visible); s.Visible = null; }
    }

    internal void CloseOfficeParts()
    {
        ReleaseOfficeAssets();
        if (officePart != null && officePart.Cache != null) officePart.Cache.Dispose();
        officePart = null;
    }
}
