using System;
using System.Runtime.InteropServices;
using System.Text;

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

    private IShellWindows windows;

    internal string Read(FileView target)
    {
        try
        {
            if (windows == null) windows = (IShellWindows)Activator.CreateInstance(Type.GetTypeFromCLSID(ShellWindowsClass));
            if (target.Desktop)
            {
                object location = 0, empty = null, desktop;
                int handle;
                int hr = windows.FindWindowSW(ref location, ref empty, 8, out handle, 1, out desktop);
                if (hr < 0) Marshal.ThrowExceptionForHR(hr);
                return hr == 0 ? ReadWindow(desktop, target) : null; // SWC_DESKTOP, SWFO_NEEDDISPATCH
            }

            int count;
            int status = windows.GetCount(out count);
            if (status < 0) Marshal.ThrowExceptionForHR(status);
            if (status != 0) return null;
            for (int i = 0; i < count; i++)
            {
                object browser;
                if (windows.Item(i, out browser) != 0) continue;
                var selected = ReadWindow(browser, target);
                if (selected != null) return selected;
            }
            return null;
        }
        catch (COMException) { Dispose(); return null; }
    }

    public void Dispose() { Release(windows); windows = null; }

    private static string ReadWindow(object window, FileView target)
    {
        try
        {
            var provider = window as IShellServiceProvider;
            if (provider == null) return null;
            var id = typeof(IShellBrowser).GUID;
            // The browser service can be per-tab. Match the actual Shell view HWND
            // rather than the frame HWND shared by all tabs.
            var service = target.Desktop ? TopLevelBrowser : id;
            IShellBrowser browser;
            if (provider.QueryService(ref service, ref id, out browser) != 0 && !target.Desktop)
            {
                service = TopLevelBrowser;
                if (provider.QueryService(ref service, ref id, out browser) != 0) return null;
            }
            if (browser == null) return null;
            try
            {
                IShellView view;
                if (browser.QueryActiveShellView(out view) != 0 || view == null) return null;
                try
                {
                    IntPtr viewWindow;
                    if (view.GetWindow(out viewWindow) != 0 || viewWindow != target.View) return null;
                    return ReadItem(view);
                }
                finally { Release(view); }
            }
            finally { Release(browser); }
        }
        catch (COMException) { return null; } // A tab may close while enumerating.
        finally { Release(window); }
    }

    private static string ReadItem(IShellView view)
    {
        IShellItemArray items;
        var iid = typeof(IShellItemArray).GUID;
        if (view.GetItemObject(1, ref iid, out items) != 0 || items == null) return null; // SVGIO_SELECTION
        try
        {
            uint count;
            IShellItem item;
            if (items.GetCount(out count) != 0 || count != 1 || items.GetItemAt(0, out item) != 0 ||
                item == null) return null;
            try
            {
                IntPtr path;
                if (item.GetDisplayName(0x80058000, out path) != 0) return null; // SIGDN_FILESYSPATH
                try { return Marshal.PtrToStringUni(path); }
                finally { Marshal.FreeCoTaskMem(path); }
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
