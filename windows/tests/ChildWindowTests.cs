using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Web.Script.Serialization;

internal static class ChildWindowTests
{
    private static readonly string Work = AppDomain.CurrentDomain.BaseDirectory;
    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static void Check(bool pass, string message) { if (!pass) throw new Exception(message); }
    private static void Wait(Func<bool> done, string message)
    {
        var t = Stopwatch.StartNew();
        while (!done()) { Check(t.ElapsedMilliseconds < 8000, message); Thread.Sleep(20); }
    }

    // Substitute only the UI executables. Exercise the real command mailbox,
    // launcher argument selection, PID binding, child edit service and disposal.
    private static int Main(string[] args)
    {
        if (args.Length != 0)
        {
            string dir = Path.GetDirectoryName(args[0]);
            if (args.Length == 2 && args[1] == "--new-window")
            {
                using (Process.Start(new ProcessStartInfo(Path.Combine(Work,"FlashPeek.Runner.exe"), "\"" + args[0] + "\"") {
                    UseShellExecute = false, CreateNoWindow = true })) { }
                return 0;
            }
            if (args.Length != 1 || !Environment.GetCommandLineArgs()[0].EndsWith("FlashPeek.Runner.exe",StringComparison.OrdinalIgnoreCase)) return 2;
            File.WriteAllText(Path.Combine(dir,"isolated"),Process.GetCurrentProcess().Id.ToString());
            File.WriteAllText(Path.Combine(dir,"ready"),"");
            File.WriteAllText(Path.Combine(Work,"launched"),dir);
            var t = Stopwatch.StartNew();
            while (Directory.Exists(dir) && !File.Exists(Path.Combine(dir,"closed")) && t.ElapsedMilliseconds < 15000) Thread.Sleep(20);
            return 0;
        }

        string docs = Directory.CreateDirectory(Path.Combine(Work,"docs")).FullName;
        string root = Directory.CreateDirectory(Path.Combine(Work,"sessions")).FullName;
        string source = Path.Combine(docs,"notes.md"), file = Path.Combine(docs,"one two.txt");
        string body = "[a](one%20two.txt#reading)\n[b]: <one two.txt>\n";
        File.WriteAllText(source,body);
        File.WriteAllText(file,"child");
        // Force a second page without creating any new renderer or recursive scan.
        for (int i = 0; i < 510; i++) File.WriteAllText(Path.Combine(docs,"row-" + i.ToString("D3") + ".txt"),"");
        var cmd = new Dictionary<string,object> { {"revision",1}, {"href","one%20two.txt#reading"} };
        Check(!PreviewCli.Parse(new[] {source}).NewWindow,"ordinary CLI must remain reusable");
        using (var folder = PreviewRequest.Stage(docs,root,sessionParts:true,readOnly:true))
        {
            var overview = (Dictionary<string,object>)Json.Deserialize<Dictionary<string,object>>(File.ReadAllText(folder.RequestPath))["overview"];
            var first = (System.Collections.ArrayList)overview["entries"];
            int index = first.Cast<Dictionary<string,object>>().ToList().FindIndex(r => (string)r["name"] == Path.GetFileName(file));
            var row = new Dictionary<string,object> { {"revision",1},{"index",index},{"name",Path.GetFileName(file)} };
            using (var child = folder.StageChildWindow(row,() => true))
            {
                Check(child != null && child.Original == file && child.ForceNewWindow && !folder.ForceNewWindow,"folder click targets a separate window");
                Check(!File.ReadAllText(child.RequestPath).Contains("\"editable\":true"),"child honors --read-only");
            }
            folder.RequestFolderPart("folder-index",0,() => true);
            var page = (List<PreviewOverview.Row>)folder.RequestFolderPart("folder-page",2,() => true);
            row["index"] = PreviewOverview.RowLimit; row["name"] = page[0].name;
            using (var later = folder.StageChildWindow(row,() => true))
                Check(later != null && later.Original == Path.Combine(docs,page[0].name),"bound sorted/paged target");
            row["index"] = 999;
            Check(folder.StageChildWindow(row,() => true) == null,"forged folder row");
            row["index"] = index; row["name"] = "../one two.txt";
            Check(folder.StageChildWindow(row,() => true) == null,"folder traversal");
        }

        string replaced = Directory.CreateDirectory(Path.Combine(Work,"replaced")).FullName;
        File.WriteAllText(Path.Combine(replaced,"same.txt"),"before");
        using (var folder = PreviewRequest.Stage(replaced,root,sessionParts:true))
        {
            Directory.Move(replaced,replaced + "-old");
            Directory.CreateDirectory(replaced);
            File.WriteAllText(Path.Combine(replaced,"same.txt"),"after");
            var stale = new Dictionary<string,object> { {"revision",1},{"index",0},{"name","same.txt"} };
            Check(folder.StageChildWindow(stale,() => true) == null,"folder identity changed");
        }
        string localUri = new Uri(file).AbsoluteUri;
        Check(PreviewRequest.MarkdownChildPath(source,"[local](" + localUri + ")",localUri) == file,"same-tree file URI");
        foreach (var href in new[] {"#here","https://example.org/a","//host/share","file://host/share","file:///relative",
            "../outside.txt","%2e%2e/outside.txt",@"\\host\share","C:relative","one.txt:stream","CON.txt","javascript:bad","%5c%5chost/share"})
            Check(PreviewRequest.MarkdownChildPath(source,"[x](" + href + ")",href) == null,"unsafe: " + href);
        Check(PreviewRequest.MarkdownChildPath(source,body,"absent.txt") == null,"not in document");
        Check(PreviewRequest.MarkdownChildPath(source,body,"one%20two.txt") == file,"angle reference");
        string childDir = null;
        try
        {
            using (var md = PreviewRequest.Stage(source,root,sessionParts:true))
            {
                string dir = Path.GetDirectoryName(md.RequestPath);
                File.WriteAllText(Path.Combine(dir,"ready"),"dismiss-v1");
                File.WriteAllText(Path.Combine(dir,"save.tmp"),"pending parent draft");
                File.WriteAllText(Path.Combine(dir,"child-open.json"),Json.Serialize(cmd));
                Wait(() => {
                    md.CheckContentActions(() => true);
                    return md.Has("child-open-result.json");
                },"no click receipt");
                Check(File.ReadAllText(Path.Combine(dir,"child-open-result.json")).Contains("\"opened\""),"child displayed");
                Check(PreviewRequest.HasChildServices,"Explorer broker must keep serving hotkeys");
                childDir = File.ReadAllText(Path.Combine(Work,"launched"));
                Check(dir != childDir && File.Exists(md.RequestPath) && !md.Has("closed") && !md.AwaitingReplacement &&
                    File.ReadAllText(Path.Combine(dir,"save.tmp")) == "pending parent draft" && File.ReadAllText(source) == body,
                    "parent and pending save unchanged");
            }
            File.WriteAllText(Path.Combine(childDir,"save.json"),"{\"revision\":1,\"body\":\"still independent\"}");
            Wait(() => File.Exists(Path.Combine(childDir,"save-result.json")),"child service died with parent");
            Check(File.ReadAllText(file) == "still independent","child can save after parent closes");
        }
        finally { if (childDir != null) File.WriteAllText(Path.Combine(childDir,"closed"),""); }
        Wait(() => !Directory.Exists(childDir),"child cleanup");
        Wait(() => !PreviewRequest.HasChildServices,"idle broker can exit");
        Console.WriteLine("PASS: folder rows, Markdown targets, restrictions, independent launch, retained draft and child lifetime");
        return 0;
    }
}
