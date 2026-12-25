using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text.RegularExpressions;

// Copies files and folders to the console's SD card over USB (MTP), into switch/<folder>:
//     SwitchCopy.exe [--check] <folder> <file or folder>...
// It touches nothing on the card but the files it was given. --check compares the sizes and writes nothing.
//     SwitchCopy.exe --get <folder> <local folder> <file name>...
// fetches files from there. Neither way asks anything, as the Explorer does: a file that is there is replaced.
public static class WpdDeploy {
    public static int Main(string[] args) {
        bool check = args.Length > 0 && args[0] == "--check", get = args.Length > 0 && args[0] == "--get";
        var rest = new List<string>(args);
        if (check || get) rest.RemoveAt(0);
        if (rest.Count < (get ? 3 : 2) || !Regex.IsMatch(rest[0], "^[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)*$")) {
            Console.Error.WriteLine("SwitchCopy [--check] <folder below switch> <file or folder>...\n" +
                                    "SwitchCopy --get <folder below switch> <local folder> <file name>...");
            return 2;
        }
        string folder = rest[0];
        rest.RemoveAt(0);
        if (get) {
            into = rest[0];
            rest.RemoveAt(0);
            Directory.CreateDirectory(into);
        } else foreach (var path in rest) if (!File.Exists(path) && !Directory.Exists(path)) { Console.Error.WriteLine("No such file: " + path); return 2; }
        try { Deploy(rest.ToArray(), folder, check); } catch (Exception e) { Console.Error.WriteLine("Failed: " + e.Message); return 1; }
        return missing == 0 ? 0 : 1;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct PROPERTYKEY {
        public Guid fmtid;
        public uint pid;
        public PROPERTYKEY(string g, uint p) { fmtid = new Guid(g); pid = p; }
    }

    [StructLayout(LayoutKind.Explicit)]
    struct PROPVARIANT {
        [FieldOffset(0)] public ushort vt;
        [FieldOffset(8)] public IntPtr ptrVal;
        [FieldOffset(8)] public ulong ulVal;
        [FieldOffset(8)] public uint u32Val;
    }

    [DllImport("ole32.dll")] static extern int PropVariantClear(ref PROPVARIANT pvar);

    [ComImport, Guid("a1567595-4c2f-4574-a6fa-ecef917b9a40"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceManager {
        void GetDevices([In, Out, MarshalAs(UnmanagedType.LPArray, ArraySubType=UnmanagedType.LPWStr)] string[] pPnPDeviceIDs, ref uint pcPnPDeviceIDs);
        void RefreshDeviceList();
        void GetDeviceFriendlyName([MarshalAs(UnmanagedType.LPWStr)] string pszPnPDeviceID, IntPtr pDeviceFriendlyName, ref uint pcchDeviceFriendlyName);
    }

    [ComImport, Guid("625e2df8-6392-4cf0-9ad1-3cfa5f17775c"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDevice {
        void Open([MarshalAs(UnmanagedType.LPWStr)] string pszPnPDeviceID, IPortableDeviceValues pClientInfo);
        void SendCommand(uint dwFlags, IPortableDeviceValues pParameters, out IPortableDeviceValues ppResults);
        void Content(out IPortableDeviceContent ppContent);
        void Capabilities(out IntPtr ppCapabilities);
        void Cancel();
        void Close();
    }

    [ComImport, Guid("6a96ed84-7c73-4480-9938-bf5af477d426"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceContent {
        void EnumObjects(uint dwFlags, [MarshalAs(UnmanagedType.LPWStr)] string pszParentObjectID, IPortableDeviceValues pFilter, out IEnumPortableDeviceObjectIDs ppEnum);
        void Properties(out IPortableDeviceProperties ppProperties);
        void Transfer(out IPortableDeviceResources ppResources);
        void CreateObjectWithPropertiesOnly(IPortableDeviceValues pValues, [MarshalAs(UnmanagedType.LPWStr)] out string ppszObjectID);
        void CreateObjectWithPropertiesAndData(IPortableDeviceValues pValues, out IStream ppData, ref uint pdwOptimalWriteBufferSize, [MarshalAs(UnmanagedType.LPWStr)] ref string ppszCookie);
        void Delete(uint dwOptions, IPortableDevicePropVariantCollection pObjectIDs, ref IntPtr ppResults);
    }

    [ComImport, Guid("fd8878ac-d841-4d17-891c-e6829cdb6934"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceResources {
        void GetSupportedResources([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, out IntPtr ppKeys);
        void GetResourceAttributes([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, ref PROPERTYKEY Key, out IntPtr ppAttributes);
        void GetStream([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, ref PROPERTYKEY Key, uint dwMode, ref uint pdwOptimalBufferSize, out IStream ppStream);
    }

    [ComImport, Guid("10ece955-cf41-4728-bfa0-41eedf1bbf19"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IEnumPortableDeviceObjectIDs {
        int Next(uint cObjects, [Out, MarshalAs(UnmanagedType.LPArray, SizeParamIndex=0, ArraySubType=UnmanagedType.LPWStr)] string[] pObjIDs, out uint pcFetched);
        void Skip(uint cObjects);
        void Reset();
        void Clone(out IEnumPortableDeviceObjectIDs ppEnum);
        void Cancel();
    }

    [ComImport, Guid("7f6d695c-03df-4439-a809-59266beee3a6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceProperties {
        void GetSupportedProperties([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, out IntPtr ppKeys);
        void GetPropertyAttributes([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, ref PROPERTYKEY Key, out IntPtr ppAttributes);
        void GetValues([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, IPortableDeviceKeyCollection pKeys, out IPortableDeviceValues ppValues);
    }

    [ComImport, Guid("6848f6f2-3155-4f86-b6f5-263eeeab3143"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceValues {
        void GetCount(out uint pcelt);
        void GetAt(uint index, ref PROPERTYKEY pKey, out PROPVARIANT pValue);
        void SetValue(ref PROPERTYKEY key, ref PROPVARIANT pValue);
        void GetValue(ref PROPERTYKEY key, out PROPVARIANT pValue);
        void SetStringValue(ref PROPERTYKEY key, [MarshalAs(UnmanagedType.LPWStr)] string Value);
        void GetStringValue(ref PROPERTYKEY key, [MarshalAs(UnmanagedType.LPWStr)] out string pValue);
        void SetUnsignedIntegerValue(ref PROPERTYKEY key, uint Value);
        void GetUnsignedIntegerValue(ref PROPERTYKEY key, out uint pValue);
        void SetSignedIntegerValue(ref PROPERTYKEY key, int Value);
        void GetSignedIntegerValue(ref PROPERTYKEY key, out int pValue);
        void SetUnsignedLargeIntegerValue(ref PROPERTYKEY key, ulong Value);
        void GetUnsignedLargeIntegerValue(ref PROPERTYKEY key, out ulong pValue);
        void SetSignedLargeIntegerValue(ref PROPERTYKEY key, long Value);
        void GetSignedLargeIntegerValue(ref PROPERTYKEY key, out long pValue);
        void SetFloatValue(ref PROPERTYKEY key, float Value);
        void GetFloatValue(ref PROPERTYKEY key, out float pValue);
        void SetErrorValue(ref PROPERTYKEY key, int Value);
        void GetErrorValue(ref PROPERTYKEY key, out int pValue);
        void SetKeyValue(ref PROPERTYKEY key, ref PROPERTYKEY Value);
        void GetKeyValue(ref PROPERTYKEY key, out PROPERTYKEY pValue);
        void SetBoolValue(ref PROPERTYKEY key, int Value);
        void GetBoolValue(ref PROPERTYKEY key, out int pValue);
        void SetIUnknownValue(ref PROPERTYKEY key, [MarshalAs(UnmanagedType.IUnknown)] object pValue);
        void GetIUnknownValue(ref PROPERTYKEY key, [MarshalAs(UnmanagedType.IUnknown)] out object ppValue);
        void SetGuidValue(ref PROPERTYKEY key, ref Guid Value);
        void GetGuidValue(ref PROPERTYKEY key, out Guid pValue);
    }

    [ComImport, Guid("dada2357-e0ad-492e-98db-dd61c53ba353"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceKeyCollection {
        void GetCount(out uint pcElems);
        void GetAt(uint dwIndex, out PROPERTYKEY pKey);
        void Add(ref PROPERTYKEY Key);
    }

    [ComImport, Guid("89b2e422-4f1b-4316-bcef-a44afea83eb3"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDevicePropVariantCollection {
        void GetCount(out uint pcElems);
        void GetAt(uint dwIndex, out PROPVARIANT pValue);
        void Add(ref PROPVARIANT pValue);
    }

    static readonly Guid CLSID_PortableDeviceManager = new Guid("0af10cec-2ecd-4b92-9581-34f6ae0637f3");
    static readonly Guid CLSID_PortableDeviceFTM = new Guid("f7c0039a-4762-488a-b4b3-760ef9a1ba9b");
    static readonly Guid CLSID_PortableDeviceValues = new Guid("0c15d503-d017-47ce-9016-7b3f978721cc");
    static readonly Guid CLSID_PortableDeviceKeyCollection = new Guid("de2d022d-2480-43be-97f0-d1fa2cf98f4f");
    static readonly Guid CLSID_PortableDevicePropVariantCollection = new Guid("08a99e2f-6d6d-4b80-af5a-baf2bcbe4cb9");

    static PROPERTYKEY WPD_OBJECT_NAME = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 4);
    static PROPERTYKEY WPD_OBJECT_ORIGINAL_FILE_NAME = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 12);
    static PROPERTYKEY WPD_OBJECT_PARENT_ID = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 3);
    static PROPERTYKEY WPD_OBJECT_SIZE = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 11);
    static PROPERTYKEY WPD_OBJECT_CONTENT_TYPE = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 7);
    static PROPERTYKEY WPD_OBJECT_FORMAT = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 6);
    static PROPERTYKEY WPD_CLIENT_NAME = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 2);
    static PROPERTYKEY WPD_CLIENT_MAJOR_VERSION = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 3);
    static PROPERTYKEY WPD_CLIENT_MINOR_VERSION = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 4);
    static PROPERTYKEY WPD_CLIENT_REVISION = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 5);
    static PROPERTYKEY WPD_CLIENT_DESIRED_ACCESS = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 9);
    static PROPERTYKEY WPD_CLIENT_SHARE_MODE = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 10);
    static PROPERTYKEY WPD_CLIENT_SECURITY_QUALITY_OF_SERVICE = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 8);
    static PROPERTYKEY WPD_RESOURCE_DEFAULT = new PROPERTYKEY("E81E79BE-34F0-41BF-B53F-F1A06AE87842", 0);
    static Guid WPD_CONTENT_TYPE_GENERIC_FILE = new Guid("0085E0A6-8D34-45D7-BC5C-447E59C73D48");
    static Guid WPD_OBJECT_FORMAT_UNSPECIFIED = new Guid("30000000-AE6C-4804-98BA-C57B46965FE7");

    static string GetObjName(IPortableDeviceProperties props, string id) {
        var keys = (IPortableDeviceKeyCollection)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceKeyCollection));
        keys.Add(ref WPD_OBJECT_ORIGINAL_FILE_NAME);
        keys.Add(ref WPD_OBJECT_NAME);
        IPortableDeviceValues vals;
        props.GetValues(id, keys, out vals);
        try { string s; vals.GetStringValue(ref WPD_OBJECT_ORIGINAL_FILE_NAME, out s); if (!string.IsNullOrEmpty(s)) return s; } catch {}
        try { string s; vals.GetStringValue(ref WPD_OBJECT_NAME, out s); return s ?? ""; } catch {}
        return "";
    }

    struct Item { public string Id; public long Size; }

    /* What a folder on the card holds, by name. */
    static Dictionary<string, Item> Children(IPortableDeviceContent content, IPortableDeviceProperties props, string parentId) {
        var found = new Dictionary<string, Item>(StringComparer.OrdinalIgnoreCase);
        var keys = (IPortableDeviceKeyCollection)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceKeyCollection));
        keys.Add(ref WPD_OBJECT_SIZE);
        IEnumPortableDeviceObjectIDs en;
        content.EnumObjects(0, parentId, null, out en);
        var ids = new string[32];
        uint fetched;
        while (en.Next(32, ids, out fetched) >= 0 && fetched > 0) {
            for (int i = 0; i < fetched; i++) {
                var item = new Item { Id = ids[i], Size = -1 };
                try {
                    IPortableDeviceValues vals;
                    ulong size;
                    props.GetValues(ids[i], keys, out vals);
                    vals.GetUnsignedLargeIntegerValue(ref WPD_OBJECT_SIZE, out size);
                    item.Size = (long)size;
                } catch {}
                found[GetObjName(props, ids[i])] = item;
            }
        }
        return found;
    }

    static string FindChild(IPortableDeviceContent content, IPortableDeviceProperties props, string parentId, string target) {
        Item item;
        return Children(content, props, parentId).TryGetValue(target, out item) ? item.Id : null;
    }

    static void DeleteObj(IPortableDeviceContent content, string id) {
        var col = (IPortableDevicePropVariantCollection)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDevicePropVariantCollection));
        PROPVARIANT pv = new PROPVARIANT();
        pv.vt = 31; // VT_LPWSTR
        pv.ptrVal = Marshal.StringToCoTaskMemUni(id);
        col.Add(ref pv);
        PropVariantClear(ref pv);
        IntPtr res = IntPtr.Zero;
        content.Delete(0, col, ref res);
    }

    static string MakeFolder(IPortableDeviceContent content, string parentId, string name) {
        var folder = new Guid("27e2e392-a111-48e0-ab0c-e17705a05f85"); // WPD_CONTENT_TYPE_FOLDER
        var vals = (IPortableDeviceValues)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceValues));
        vals.SetStringValue(ref WPD_OBJECT_PARENT_ID, parentId);
        vals.SetStringValue(ref WPD_OBJECT_NAME, name);
        vals.SetStringValue(ref WPD_OBJECT_ORIGINAL_FILE_NAME, name);
        vals.SetGuidValue(ref WPD_OBJECT_CONTENT_TYPE, ref folder);
        string made;
        content.CreateObjectWithPropertiesOnly(vals, out made);
        return made;
    }

    static void UploadFile(IPortableDeviceContent content, string parentId, string localPath, string remoteName) {
        var fi = new FileInfo(localPath);
        var vals = (IPortableDeviceValues)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceValues));
        vals.SetStringValue(ref WPD_OBJECT_PARENT_ID, parentId);
        vals.SetStringValue(ref WPD_OBJECT_NAME, remoteName);
        vals.SetStringValue(ref WPD_OBJECT_ORIGINAL_FILE_NAME, remoteName);
        vals.SetUnsignedLargeIntegerValue(ref WPD_OBJECT_SIZE, (ulong)fi.Length);
        vals.SetGuidValue(ref WPD_OBJECT_CONTENT_TYPE, ref WPD_CONTENT_TYPE_GENERIC_FILE);
        vals.SetGuidValue(ref WPD_OBJECT_FORMAT, ref WPD_OBJECT_FORMAT_UNSPECIFIED);

        IStream dst;
        uint bufSz = 0;
        string cookie = null;
        content.CreateObjectWithPropertiesAndData(vals, out dst, ref bufSz, ref cookie);
        int chunk = (int)(bufSz > 0 ? Math.Min(bufSz, 1024 * 1024) : 262144);
        byte[] buf = new byte[chunk];
        IntPtr writtenPtr = Marshal.AllocHGlobal(4);
        try {
            using (var fs = File.OpenRead(localPath)) {
                int r;
                while ((r = fs.Read(buf, 0, buf.Length)) > 0) {
                    dst.Write(buf, r, writtenPtr);
                }
            }
            dst.Commit(0);
        } finally {
            Marshal.FreeHGlobal(writtenPtr);
            Marshal.ReleaseComObject(dst);
        }
    }

    static string into; // --get: where the files go
    static int copied, kept, missing;
    static long bytes;

    /* Fetches one file; written under another name first, so that a broken fetch leaves the old copy. */
    static void Get(IPortableDeviceContent content, Dictionary<string, Item> there, string name) {
        Item item;
        if (!there.TryGetValue(name, out item)) { missing++; Console.WriteLine("Not on the card: " + name); return; }
        IPortableDeviceResources resources;
        IStream src;
        uint best = 0;
        content.Transfer(out resources);
        resources.GetStream(item.Id, ref WPD_RESOURCE_DEFAULT, 0, ref best, out src);
        string path = Path.Combine(into, name), part = path + ".part";
        var buf = new byte[best > 0 ? Math.Min(best, 1024 * 1024) : 262144];
        IntPtr read = Marshal.AllocHGlobal(4);
        long got = 0;
        try {
            using (var fs = File.Create(part)) {
                for (;;) {
                    src.Read(buf, buf.Length, read);
                    int r = Marshal.ReadInt32(read);
                    if (r <= 0) break;
                    fs.Write(buf, 0, r);
                    got += r;
                }
            }
        } finally {
            Marshal.FreeHGlobal(read);
            Marshal.ReleaseComObject(src);
        }
        if (item.Size >= 0 && got != item.Size) { missing++; Console.WriteLine("Broke off: " + name + " (" + got + " of " + item.Size + ")"); return; }
        File.Delete(path);
        File.Move(part, path);
        copied++; bytes += got;
        Console.WriteLine(name + "  " + got + " bytes");
    }

    static void Put(IPortableDeviceContent content, IPortableDeviceProperties props, string dir, string path, bool check) {
        if (Directory.Exists(path)) {
            string name = Path.GetFileName(path.TrimEnd('\\', '/'));
            string made = FindChild(content, props, dir, name);
            if (made == null && check) { missing++; Console.WriteLine("Not on the card: " + path); return; }
            PutAll(content, props, made ?? MakeFolder(content, dir, name), path, check);
        } else {
            PutFile(content, props, dir, Children(content, props, dir), path, check);
        }
    }

    static void PutAll(IPortableDeviceContent content, IPortableDeviceProperties props, string dir, string local, bool check) {
        var there = Children(content, props, dir);
        foreach (var file in Directory.GetFiles(local)) PutFile(content, props, dir, there, file, check);
        foreach (var sub in Directory.GetDirectories(local)) Put(content, props, dir, sub, check);
    }

    const long ALWAYS = 1024 * 1024; // bytes; settings may change and keep their size

    /* A program and a small file are always replaced; else a file of the same size was copied before. A copy that broke off
     * has another size. */
    static void PutFile(IPortableDeviceContent content, IPortableDeviceProperties props, string dir, Dictionary<string, Item> there,
                        string file, bool check) {
        string name = Path.GetFileName(file);
        long size = new FileInfo(file).Length;
        Item old;
        bool present = there.TryGetValue(name, out old);
        bool same = present && old.Size == size;
        if (check) {
            copied++; bytes += size;
            if (!same) { missing++; Console.WriteLine("Not the same on the card: " + file + " (" + (present ? old.Size : -1) + " of " + size + ")"); }
            return;
        }
        if (same && size > ALWAYS && !name.EndsWith(".nro", StringComparison.OrdinalIgnoreCase)) { kept++; return; }
        if (present) DeleteObj(content, old.Id);
        var clock = Stopwatch.StartNew();
        UploadFile(content, dir, file, name);
        copied++; bytes += size;
        Console.WriteLine(name + "  " + (size / 1048576.0).ToString("F1") + " MiB, " +
                          (size / 1048576.0 / Math.Max(0.001, clock.Elapsed.TotalSeconds)).ToString("F1") + " MiB/s; " +
                          (bytes / 1048576.0).ToString("F0") + " MiB so far");
    }

    public static void Deploy(string[] paths, string folder, bool check) {
        var mgr = (IPortableDeviceManager)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceManager));
        uint count = 0;
        mgr.GetDevices(null, ref count);
        if (count == 0) throw new Exception("No WPD/MTP devices found");
        var devIds = new string[count];
        mgr.GetDevices(devIds, ref count);

        string swId = null;
        foreach (var id in devIds) {
            uint len = 0;
            mgr.GetDeviceFriendlyName(id, IntPtr.Zero, ref len);
            IntPtr mem = Marshal.AllocHGlobal((int)len * 2);
            try {
                mgr.GetDeviceFriendlyName(id, mem, ref len);
                string name = Marshal.PtrToStringUni(mem);
                if (name != null && name.IndexOf("Switch", StringComparison.OrdinalIgnoreCase) >= 0) {
                    Console.WriteLine("Connected WPD device: " + name);
                    swId = id;
                    break;
                }
            } finally { Marshal.FreeHGlobal(mem); }
        }
        if (swId == null) throw new Exception("Nintendo Switch 2 WPD device not found");

        var dev = (IPortableDevice)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceFTM));
        var ci = (IPortableDeviceValues)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceValues));
        ci.SetStringValue(ref WPD_CLIENT_NAME, "ReforgedDeploy");
        ci.SetUnsignedIntegerValue(ref WPD_CLIENT_MAJOR_VERSION, 1);
        ci.SetUnsignedIntegerValue(ref WPD_CLIENT_MINOR_VERSION, 0);
        ci.SetUnsignedIntegerValue(ref WPD_CLIENT_REVISION, 0);
        ci.SetUnsignedIntegerValue(ref WPD_CLIENT_DESIRED_ACCESS, 0xC0000000u); // GENERIC_READ | GENERIC_WRITE
        ci.SetUnsignedIntegerValue(ref WPD_CLIENT_SHARE_MODE, 0x3u); // FILE_SHARE_READ | FILE_SHARE_WRITE
        ci.SetUnsignedIntegerValue(ref WPD_CLIENT_SECURITY_QUALITY_OF_SERVICE, 0x00020000u); // SECURITY_IMPERSONATION
        dev.Open(swId, ci);
        try {
            IPortableDeviceContent content;
            dev.Content(out content);
            IPortableDeviceProperties props;
            content.Properties(out props);

            string sdId = FindChild(content, props, "DEVICE", "SD Card");
            if (sdId == null) throw new Exception("SD Card not found");
            string swDir = FindChild(content, props, sdId, "switch");
            if (swDir == null) throw new Exception("switch folder not found");
            string dir = swDir;
            foreach (var part in folder.Split('/')) {
                string next = FindChild(content, props, dir, part);
                if (next == null) {
                    if (check || into != null) throw new Exception("switch/" + folder + " is not on the card");
                    Console.WriteLine("Making folder " + part);
                    next = MakeFolder(content, dir, part);
                }
                dir = next;
            }
            var clock = Stopwatch.StartNew();
            var there = into != null ? Children(content, props, dir) : null;
            foreach (var path in paths) if (into != null) Get(content, there, path); else Put(content, props, dir, path, check);
            Console.WriteLine((check ? "Checked " : into != null ? "Fetched " : "Copied ") + copied + " files, " + (bytes / 1048576.0).ToString("F0") + " MiB, in " +
                              clock.Elapsed.TotalSeconds.ToString("F0") + " s; " + kept + " were there; " + missing + " missing or of another size.");
        } finally {
            dev.Close();
        }
    }
}
