using System;
using System.Collections.Generic;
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

// The broker keeps this immutable snapshot; only position/count leave the broker.
internal sealed class ShellPreviewSelection
{
    internal const int Limit = 4096;
    private readonly string[] paths;
    private readonly int focused;
    private static readonly StringComparer Names = StringComparer.OrdinalIgnoreCase;

    private ShellPreviewSelection(string[] paths, int focused)
    { this.paths = paths; this.focused = focused; }

    internal string Current { get { return paths[focused]; } }
    internal int Count { get { return paths.Length; } }

    internal static ShellPreviewSelection Create(string[] orderedPaths, string focusedPath)
    {
        if (orderedPaths.Length == 0 || orderedPaths.Length > Limit) return null;
        int focused = 0;
        var unique = orderedPaths.Length > 1 ? new HashSet<string>(Names) : null;
        for (int i = 0; i < orderedPaths.Length; ++i)
        {
            string path = orderedPaths[i];
            if (String.IsNullOrEmpty(path) || unique != null && (!PreviewRequest.IsLocalPath(path) || !unique.Add(path)))
                return null;
            if (Names.Equals(path, focusedPath)) focused = i;
        }
        return new ShellPreviewSelection((string[])orderedPaths.Clone(), focused);
    }

    internal bool SameAs(ShellPreviewSelection other)
    {
        if (other == null || Count != other.Count || focused != other.focused) return false;
        for (int i = 0; i < Count; ++i)
            if (!Names.Equals(paths[i], other.paths[i])) return false;
        return true;
    }

    internal int IndexOf(string path)
    {
        for (int i = 0; i < Count; ++i)
            if (Names.Equals(paths[i], path)) return i;
        return -1;
    }

    internal string Adjacent(int index, bool previous, int steps = 1)
    {
        return paths[(index + Count + (previous ? -steps : steps)) % Count];
    }
}

internal sealed class ShellSelection : IDisposable
{
    private static readonly Guid ShellWindowsClass = new Guid("9BA05972-F6A8-11CF-A442-00A0C90A8F39");
    private static readonly Guid TopLevelBrowser = new Guid("4C96BE40-915C-11CF-99D3-00AA004AE837");
    private static readonly int[] ShellRetryDelays = { 10, 20, 40, 80, 120, 150 };

    private IShellWindows windows;

    internal void Prewarm()
    {
        try
        {
            if (windows == null) windows = (IShellWindows)Activator.CreateInstance(Type.GetTypeFromCLSID(ShellWindowsClass));
        }
        catch (COMException) { Dispose(); } // The normal read can try again after Explorer starts.
    }

    internal ShellPreviewSelection Read(FileView target, Func<bool> current, Action<int> wait)
    {
        return ReadStable(current,
            (out ShellPreviewSelection value) => TryRead(target, out value), wait);
    }

    // False means the captured view wasn't ready. Never retry a confirmed
    // empty or ineligible selection, and never follow focus to another view.
    internal delegate bool ReadAttempt(out ShellPreviewSelection value);

    internal static ShellPreviewSelection ReadStable(Func<bool> focused, ReadAttempt read, Action<int> wait)
    {
        for (int retry = 0; focused(); retry++)
        {
            ShellPreviewSelection value;
            bool available = read(out value);
            if (!focused()) return null;
            if (available) return value;
            if (retry == ShellRetryDelays.Length) return null;
            int remaining = ShellRetryDelays[retry];
            while (remaining > 0 && focused())
            {
                int slice = Math.Min(remaining, 25);
                wait(slice);
                remaining -= slice;
            }
        }
        return null;
    }

    private bool TryRead(FileView target, out ShellPreviewSelection selected)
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

    private static bool TryReadWindow(object window, FileView target, out ShellPreviewSelection selected)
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
                    return TryReadItems(view, target, out selected);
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

    private static bool TryReadItems(IShellView view, FileView target, out ShellPreviewSelection selected)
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
            if (count == 1)
            {
                string path;
                status = PathAt(items, 0, out path);
                if (status == 0) selected = ShellPreviewSelection.Create(new[] { path }, null);
                return !ShellBusy(status);
            }
            if (target.Desktop || count < 2 || count > ShellPreviewSelection.Limit) return true;
        }
        finally { Release(items); }

        // Ask the actual focused tab for its selected items in view order,
        // not the directory's natural order or the order in which clicks arrived.
        var folder = view as IFolderView2;
        if (folder == null) return true;
        status = folder.Items(0x80000001, ref iid, out items); // SVGIO_SELECTION | SVGIO_FLAG_VIEWORDER
        try
        {
            if (status != 0 || items == null) return !ShellBusy(status);
            uint count;
            status = items.GetCount(out count);
            if (status != 0 || count < 2 || count > ShellPreviewSelection.Limit) return !ShellBusy(status);
            var paths = new string[count];
            for (uint i = 0; i < count; ++i)
            {
                if (i % 32 == 0 && !target.StillFocused()) return false;
                status = PathAt(items, i, out paths[i]);
                if (status != 0 || paths[i] == null) return !ShellBusy(status);
            }

            string focusedPath = null;
            int focused;
            status = folder.GetFocusedItem(out focused);
            if (ShellBusy(status)) return false;
            if (status == 0 && focused >= 0)
            {
                IShellItem item;
                iid = typeof(IShellItem).GUID;
                status = folder.GetItem(focused, ref iid, out item);
                try
                {
                    if (status == 0 && item != null) status = FilePath(item, out focusedPath);
                    if (ShellBusy(status)) return false;
                }
                finally { Release(item); }
            }
            selected = ShellPreviewSelection.Create(paths, focusedPath);
            return true;
        }
        finally { Release(items); }
    }

    private static int PathAt(IShellItemArray items, uint index, out string path)
    {
        path = null;
        IShellItem item;
        int status = items.GetItemAt(index, out item);
        try { return status == 0 && item != null ? FilePath(item, out path) : status; }
        finally { Release(item); }
    }

    private static int FilePath(IShellItem item, out string path)
    {
        IntPtr value;
        int status = item.GetDisplayName(0x80058000, out value); // SIGDN_FILESYSPATH
        try { path = status == 0 ? Marshal.PtrToStringUni(value) : null; }
        finally { Marshal.FreeCoTaskMem(value); }
        return status;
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

    [ComImport, Guid("1AF3A467-214F-4298-908E-06B03E0B39F9"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IFolderView2
    {
        // Flatten the IFolderView slots before the IFolderView2 methods.
        void GetCurrentViewMode(); void SetCurrentViewMode(); void GetFolder(); void Item(); void ItemCount();
        [PreserveSig] int Items(uint flags, ref Guid iid, out IShellItemArray items);
        void GetSelectionMarkedItem();
        [PreserveSig] int GetFocusedItem(out int index);
        void GetItemPosition(); void GetSpacing(); void GetDefaultSpacing(); void GetAutoArrange();
        void SelectItem(); void SelectAndPositionItems();
        void SetGroupBy(); void GetGroupBy(); void SetViewProperty(); void GetViewProperty(); void SetTileViewProperties();
        void SetExtendedTileViewProperties(); void SetText(); void SetCurrentFolderFlags(); void GetCurrentFolderFlags();
        void GetSortColumnCount(); void SetSortColumns(); void GetSortColumns();
        [PreserveSig] int GetItem(int index, ref Guid iid, out IShellItem item);
    }

    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellItem
    {
        void BindToHandler(); void GetParent();
        [PreserveSig] int GetDisplayName(uint kind, out IntPtr path);
    }
}
