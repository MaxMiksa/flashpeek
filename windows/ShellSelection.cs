using System;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

internal struct FileView
{
    internal IntPtr Root, View, Focus;
    internal bool Desktop;

    internal static bool TryCapture(out FileView result)
    {
        result = new FileView();
        var info = new GuiThreadInfo { Size = Marshal.SizeOf(typeof(GuiThreadInfo)) };
        // Ignore menus, mouse capture, and text carets before looking for a file list.
        if (!GetGUIThreadInfo(0, ref info) || info.Focus == IntPtr.Zero ||
            info.Capture != IntPtr.Zero || info.Caret != IntPtr.Zero || (info.Flags & 0x1E) != 0)
            return false;

        var name = new StringBuilder(64);
        var root = GetAncestor(info.Focus, 2); // GA_ROOT, not the owner of a dialog.
        string rootClass = ClassOf(root, name);
        bool desktop = rootClass == "Progman" || rootClass == "WorkerW";
        if (!desktop && rootClass != "CabinetWClass" && rootClass != "ExploreWClass")
            return false;

        string focusedClass = ClassOf(info.Focus, name);
        if (focusedClass != "DirectUIHWND" && focusedClass != "SysListView32" &&
            focusedClass != "SHELLDLL_DefView")
            return false;

        for (var parent = info.Focus; parent != IntPtr.Zero && parent != root; parent = GetParent(parent))
        {
            if (ClassOf(parent, name) != "SHELLDLL_DefView") continue;
            if (root != GetForegroundWindow()) return false;
            result = new FileView { Root = root, View = parent, Focus = info.Focus, Desktop = desktop };
            return true;
        }
        return false;
    }

    internal bool StillFocused()
    {
        FileView current;
        return TryCapture(out current) && current.Root == Root &&
            current.View == View && current.Focus == Focus;
    }

    private static string ClassOf(IntPtr window, StringBuilder name)
    {
        return GetClassName(window, name, name.Capacity) == 0 ? "" : name.ToString();
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct GuiThreadInfo
    {
        internal int Size, Flags;
        internal IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
        internal int Left, Top, Right, Bottom;
    }

    [DllImport("user32.dll")] private static extern bool GetGUIThreadInfo(uint thread, ref GuiThreadInfo info);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern IntPtr GetAncestor(IntPtr window, uint flag);
    [DllImport("user32.dll")] private static extern IntPtr GetParent(IntPtr window);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(IntPtr window, StringBuilder name, int length);
}

internal sealed class ShellSelection : IDisposable
{
    private static readonly Guid ShellWindowsClass = new Guid("9BA05972-F6A8-11CF-A442-00A0C90A8F39");
    private static readonly Guid TopLevelBrowser = new Guid("4C96BE40-915C-11CF-99D3-00AA004AE837");
    private static readonly int[] ShellRetryDelays = { 25, 50, 100, 200, 200, 200 };

    private IShellWindows windows;

    internal string Read(FileView target)
    {
        return ReadStable(target.StillFocused, (out string path) => TryRead(target, out path), Thread.Sleep);
    }

    // False means the captured view wasn't ready, not that it had no single
    // selection. Never retry a confirmed empty/multiple selection or follow focus.
    internal delegate bool ReadAttempt(out string path);

    internal static string ReadStable(Func<bool> focused, ReadAttempt read, Action<int> wait)
    {
        for (int retry = 0; focused(); retry++)
        {
            string path;
            bool available = read(out path);
            if (!focused()) return null;
            if (available) return path;
            if (retry == ShellRetryDelays.Length) return null;
            wait(ShellRetryDelays[retry]);
        }
        return null;
    }

    private bool TryRead(FileView target, out string selected)
    {
        selected = null;
        try
        {
            if (windows == null) windows = (IShellWindows)Activator.CreateInstance(Type.GetTypeFromCLSID(ShellWindowsClass));
            if (target.Desktop)
            {
                object location = 0, empty = null, desktop;
                int handle;
                int hr = windows.FindWindowSW(ref location, ref empty, 8, out handle, 1, out desktop);
                if (hr == 0) return TryReadWindow(desktop, target, out selected); // SWC_DESKTOP, SWFO_NEEDDISPATCH
                Release(desktop);
                if (hr < 0) Marshal.ThrowExceptionForHR(hr);
                return false;
            }

            int count;
            int status = windows.GetCount(out count);
            if (status < 0) Marshal.ThrowExceptionForHR(status);
            if (status != 0) return false;
            for (int i = 0; i < count; i++)
            {
                object browser;
                if (windows.Item(i, out browser) != 0) { Release(browser); continue; }
                if (TryReadWindow(browser, target, out selected)) return true;
            }
            return false;
        }
        catch (COMException error)
        {
            Dispose();
            return !ShellBusy(error.ErrorCode);
        }
    }

    public void Dispose() { Release(windows); windows = null; }

    private static bool TryReadWindow(object window, FileView target, out string selected)
    {
        selected = null;
        try
        {
            var provider = window as IShellServiceProvider;
            if (provider == null) return false;
            var id = typeof(IShellBrowser).GUID;
            // The browser service can be per-tab. Match the actual Shell view HWND
            // rather than the frame HWND shared by all tabs.
            var service = target.Desktop ? TopLevelBrowser : id;
            IShellBrowser browser;
            int status = provider.QueryService(ref service, ref id, out browser);
            if (status != 0 && !target.Desktop)
            {
                Release(browser);
                service = TopLevelBrowser;
                status = provider.QueryService(ref service, ref id, out browser);
            }
            if (browser == null) return false;
            try
            {
                IShellView view;
                if (status != 0) return false;
                int active = browser.QueryActiveShellView(out view);
                if (view == null) return false;
                try
                {
                    IntPtr viewWindow;
                    if (active != 0 || view.GetWindow(out viewWindow) != 0 || viewWindow != target.View) return false;
                    return TryReadItem(view, out selected);
                }
                finally { Release(view); }
            }
            finally { Release(browser); }
        }
        catch (COMException) { return false; } // A tab may close while enumerating.
        finally { Release(window); }
    }

    private static bool ShellBusy(int status)
    {
        switch (unchecked((uint)status))
        {
            case 0x80010001: // RPC_E_CALL_REJECTED
            case 0x80010007: // RPC_E_SERVER_DIED
            case 0x80010012: // RPC_E_SERVER_DIED_DNE
            case 0x80010108: // RPC_E_DISCONNECTED
            case 0x8001010A: // RPC_E_SERVERCALL_RETRYLATER
            case 0x8001010B: // RPC_E_SERVERCALL_REJECTED
            case 0x800401FD: // CO_E_OBJNOTCONNECTED
            case 0x800706BA: // RPC_S_SERVER_UNAVAILABLE
            case 0x80080005: // CO_E_SERVER_EXEC_FAILURE
                return true;
            default:
                return false;
        }
    }

    private static bool TryReadItem(IShellView view, out string selected)
    {
        selected = null;
        IShellItemArray items;
        var iid = typeof(IShellItemArray).GUID;
        int status = view.GetItemObject(1, ref iid, out items); // SVGIO_SELECTION
        if (items == null) return !ShellBusy(status);
        try
        {
            if (status != 0) return !ShellBusy(status);
            uint count;
            status = items.GetCount(out count);
            if (status != 0) return !ShellBusy(status);
            if (count != 1) return true;
            IShellItem item;
            status = items.GetItemAt(0, out item);
            if (item == null) return !ShellBusy(status);
            try
            {
                if (status != 0) return !ShellBusy(status);
                IntPtr path;
                status = item.GetDisplayName(0x80058000, out path); // SIGDN_FILESYSPATH
                try { if (status == 0) selected = Marshal.PtrToStringUni(path); }
                finally { Marshal.FreeCoTaskMem(path); }
                return !ShellBusy(status);
            }
            finally { Release(item); }
        }
        finally { Release(items); }
    }

    internal static void Locate(string file)
    {
        if (System.IO.Directory.Exists(file))
        {
            if (PreviewRequest.IsLocalTarget(file) && !PreviewEdit.IsRedirected(file))
                ShellExecute(IntPtr.Zero, "explore", file, null, null, 1);
            return;
        }
        if (!System.IO.File.Exists(file)) return;
        var pidl = ILCreateFromPath(file);
        if (pidl == IntPtr.Zero) return;
        try { SHOpenFolderAndSelectItems(pidl, 0, IntPtr.Zero, 0); }
        finally { Marshal.FreeCoTaskMem(pidl); }
    }

    internal static bool OpenDefault(string file)
    {
        return ShellExecute(IntPtr.Zero, "open", file, null, System.IO.Path.GetDirectoryName(file), 1).ToInt64() > 32;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr ShellExecute(IntPtr window, string operation, string file, string parameters, string directory, int show);

    private static void Release(object instance)
    {
        if (instance != null) Marshal.ReleaseComObject(instance);
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr ILCreateFromPath(string path);
    [DllImport("shell32.dll")]
    private static extern int SHOpenFolderAndSelectItems(IntPtr pidl, uint count, IntPtr children, uint flags);

    // Unused members preserve the SDK vtable slots; only the typed members are called.
    [ComImport, Guid("85CB6900-4D95-11CF-960C-0080C7F4EE85"), InterfaceType(ComInterfaceType.InterfaceIsDual)]
    private interface IShellWindows
    {
        [PreserveSig] int GetCount(out int count);
        [PreserveSig] int Item([MarshalAs(UnmanagedType.Struct)] object index,
            [MarshalAs(UnmanagedType.IDispatch)] out object window);
        void NewEnum(); void Register(); void RegisterPending(); void Revoke(); void OnNavigate(); void OnActivated();
        [PreserveSig] int FindWindowSW([MarshalAs(UnmanagedType.Struct)] ref object location,
            [MarshalAs(UnmanagedType.Struct)] ref object root, int kind, out int handle, int options,
            [MarshalAs(UnmanagedType.IDispatch)] out object window);
    }

    [ComImport, Guid("6D5140C1-7436-11CE-8034-00AA006009FA"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellServiceProvider
    {
        [PreserveSig] int QueryService(ref Guid service, ref Guid iid, out IShellBrowser browser);
    }

    [ComImport, Guid("000214E2-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellBrowser
    {
        void GetWindow(); void ContextSensitiveHelp(); void InsertMenusSB(); void SetMenuSB(); void RemoveMenusSB();
        void SetStatusTextSB(); void EnableModelessSB(); void TranslateAcceleratorSB(); void BrowseObject();
        void GetViewStateStream(); void GetControlWindow(); void SendControlMsg();
        [PreserveSig] int QueryActiveShellView(out IShellView view);
    }

    [ComImport, Guid("000214E3-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellView
    {
        [PreserveSig] int GetWindow(out IntPtr window);
        void ContextSensitiveHelp(); void TranslateAccelerator(); void EnableModeless();
        void UIActivate(); void Refresh(); void CreateViewWindow(); void DestroyViewWindow();
        void GetCurrentInfo(); void AddPropertySheetPages(); void SaveViewState(); void SelectItem();
        [PreserveSig] int GetItemObject(uint selection, ref Guid iid, out IShellItemArray items);
    }

    [ComImport, Guid("B63EA76D-1F85-456F-A19C-48159EFA858B"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellItemArray
    {
        void BindToHandler(); void GetPropertyStore(); void GetPropertyDescriptionList(); void GetAttributes();
        [PreserveSig] int GetCount(out uint count);
        [PreserveSig] int GetItemAt(uint index, out IShellItem item);
    }

    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellItem
    {
        void BindToHandler(); void GetParent();
        [PreserveSig] int GetDisplayName(uint kind, out IntPtr path);
    }
}
