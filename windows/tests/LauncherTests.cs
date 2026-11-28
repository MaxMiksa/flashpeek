using System;

internal static class LauncherTests
{
    private const string Root = @"C:\Users\Example User\AppData\Roaming\dev.bettercodex.workspace-preview\requests\";
    private const string Id = "01234567-89ab-4cde-8123-456789abcdef";
    private const string Dismiss = "--dismiss-preview=";

    private static int Main()
    {
        string file = Root + Id + @"\request.bcpreview";
        string shell = Root + @"windows\" + Id + @"\request.bcpreview";
        Check(file, false, file);
        Check(shell, false, shell.Replace('\\', '/'));
        Check(file, true, Dismiss + file);
        Check(shell, true, Dismiss + shell, "--space");
        Check(null, false, file, "--space");
        Check(null, true, Dismiss + file, "--unknown");
        Check(null, false);
        Check(null, false, Root + @"..\" + Id + @"\request.bcpreview");
        Check(null, false, Root + Id + @"\request.bcpreview:stream");
        Check(null, false, @"D:\elsewhere\" + Id + @"\request.bcpreview");
        Console.WriteLine("Launcher argument and staging scope: 10 passed.");
        return 0;
    }

    private static void Check(string expected, bool closing, params string[] args)
    {
        string actual;
        bool dismiss;
        bool valid = PreviewLauncher.TryRequest(Root, args, out actual, out dismiss);
        if (valid != (expected != null) || actual != expected || valid && dismiss != closing)
            throw new InvalidOperationException("Unexpected launcher arguments: " + String.Join(" ", args));
    }
}
