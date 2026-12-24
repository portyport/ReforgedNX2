# Copies the engine's logs (and the newest crash report) from the console's SD card over USB: reads only.
param(
    [Parameter(Mandatory=$true)][string]$OutDir,
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Folder = 'reforged-nx'
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

Add-Type -Language CSharp @"
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;

public static class WpdPull {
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
        void Delete(uint dwOptions, IntPtr pObjectIDs, ref IntPtr ppResults);
    }

    [ComImport, Guid("fd8878ac-d841-4d17-891c-e6829cdb6934"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPortableDeviceResources {
        void GetSupportedResources([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, out IntPtr ppKeys);
        void GetResourceAttributes([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, ref PROPERTYKEY Key, out IPortableDeviceValues ppResourceAttributes);
        void GetStream([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, ref PROPERTYKEY Key, uint dwMode, ref uint pdwOptimalBufferSize, out IStream ppStream);
        void Delete([MarshalAs(UnmanagedType.LPWStr)] string pszObjectID, IntPtr pKeys);
        void Cancel();
        void CreateResource(IPortableDeviceValues pResourceAttributes, out IStream ppData, ref uint pdwOptimalWriteBufferSize, [MarshalAs(UnmanagedType.LPWStr)] ref string ppszCookie);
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

    static readonly Guid CLSID_PortableDeviceManager = new Guid("0af10cec-2ecd-4b92-9581-34f6ae0637f3");
    static readonly Guid CLSID_PortableDeviceFTM = new Guid("f7c0039a-4762-488a-b4b3-760ef9a1ba9b");
    static readonly Guid CLSID_PortableDeviceValues = new Guid("0c15d503-d017-47ce-9016-7b3f978721cc");
    static readonly Guid CLSID_PortableDeviceKeyCollection = new Guid("de2d022d-2480-43be-97f0-d1fa2cf98f4f");

    static PROPERTYKEY WPD_OBJECT_NAME = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 4);
    static PROPERTYKEY WPD_OBJECT_ORIGINAL_FILE_NAME = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 12);
    static PROPERTYKEY WPD_OBJECT_SIZE = new PROPERTYKEY("EF6B490D-5CD8-437A-AFFC-DA8B60EE4A3C", 11);
    static PROPERTYKEY WPD_RESOURCE_DEFAULT = new PROPERTYKEY("E81E79BE-34F0-41BF-B53F-F1A06AE87842", 0);
    static PROPERTYKEY WPD_CLIENT_NAME = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 2);
    static PROPERTYKEY WPD_CLIENT_MAJOR_VERSION = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 3);
    static PROPERTYKEY WPD_CLIENT_MINOR_VERSION = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 4);
    static PROPERTYKEY WPD_CLIENT_REVISION = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 5);
    static PROPERTYKEY WPD_CLIENT_DESIRED_ACCESS = new PROPERTYKEY("204D9F0C-2292-4080-9F42-40664E70F859", 9);

    static string GetObjName(IPortableDeviceProperties props, string id, out ulong size) {
        size = 0;
        var keys = (IPortableDeviceKeyCollection)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceKeyCollection));
        keys.Add(ref WPD_OBJECT_ORIGINAL_FILE_NAME);
        keys.Add(ref WPD_OBJECT_NAME);
        keys.Add(ref WPD_OBJECT_SIZE);
        IPortableDeviceValues vals;
        props.GetValues(id, keys, out vals);
        try { vals.GetUnsignedLargeIntegerValue(ref WPD_OBJECT_SIZE, out size); } catch {}
        try { string s; vals.GetStringValue(ref WPD_OBJECT_ORIGINAL_FILE_NAME, out s); if (!string.IsNullOrEmpty(s)) return s; } catch {}
        try { string s; vals.GetStringValue(ref WPD_OBJECT_NAME, out s); return s ?? ""; } catch {}
        return "";
    }

    static string FindChild(IPortableDeviceContent content, IPortableDeviceProperties props, string parentId, string target) {
        IEnumPortableDeviceObjectIDs en;
        content.EnumObjects(0, parentId, null, out en);
        var ids = new string[32];
        uint fetched;
        while (en.Next(32, ids, out fetched) == 0 && fetched > 0) {
            for (int i = 0; i < fetched; i++) {
                ulong sz;
                string n = GetObjName(props, ids[i], out sz);
                if (string.Equals(n, target, StringComparison.OrdinalIgnoreCase)) return ids[i];
            }
        }
        return null;
    }

    static void DownloadFile(IPortableDeviceResources res, string objId, string dstPath) {
        uint optBuf = 0;
        IStream src;
        res.GetStream(objId, ref WPD_RESOURCE_DEFAULT, 0 /* STGM_READ */, ref optBuf, out src);
        int chunk = (int)(optBuf > 0 ? Math.Min(optBuf, 1024 * 1024) : 262144);
        byte[] buf = new byte[chunk];
        IntPtr readPtr = Marshal.AllocHGlobal(4);
        try {
            using (var fs = File.Create(dstPath)) {
                while (true) {
                    src.Read(buf, buf.Length, readPtr);
                    int r = Marshal.ReadInt32(readPtr);
                    if (r <= 0) break;
                    fs.Write(buf, 0, r);
                }
            }
        } finally {
            Marshal.FreeHGlobal(readPtr);
            Marshal.ReleaseComObject(src);
        }
    }

    static void PullLogsFrom(IPortableDeviceContent content, IPortableDeviceProperties props, IPortableDeviceResources res, string dirId, string label, string outDir) {
        Console.WriteLine("=== Listing " + label + " ===");
        IEnumPortableDeviceObjectIDs en;
        content.EnumObjects(0, dirId, null, out en);
        var ids = new string[64];
        uint fetched;
        while (en.Next(64, ids, out fetched) == 0 && fetched > 0) {
            for (int i = 0; i < fetched; i++) {
                ulong sz;
                string n = GetObjName(props, ids[i], out sz);
                Console.WriteLine("  " + n + " (" + sz + " bytes)");
                string lo = n.ToLowerInvariant();
                if (lo.EndsWith(".log") || lo.EndsWith(".txt") || lo.EndsWith(".jsonl") || lo.EndsWith(".csv")) {
                    string dst = Path.Combine(outDir, n);
                    DownloadFile(res, ids[i], dst);
                    Console.WriteLine("    -> pulled to " + dst);
                }
            }
        }
    }

    public static void Pull(string outDir, string folder) {
        var mgr = (IPortableDeviceManager)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceManager));
        uint count = 0;
        mgr.GetDevices(null, ref count);
        if (count == 0) throw new Exception("No WPD/MTP devices found");
        var devIds = new string[count];
        mgr.GetDevices(devIds, ref count);
        string targetId = null;
        foreach (var id in devIds) {
            uint len = 0;
            mgr.GetDeviceFriendlyName(id, IntPtr.Zero, ref len);
            IntPtr buf = Marshal.AllocHGlobal((int)(len * 2 + 2));
            try {
                mgr.GetDeviceFriendlyName(id, buf, ref len);
                string name = Marshal.PtrToStringUni(buf);
                if (name != null && name.IndexOf("Switch", StringComparison.OrdinalIgnoreCase) >= 0) {
                    targetId = id;
                    Console.WriteLine("Connected WPD device: " + name);
                    break;
                }
            } finally { Marshal.FreeHGlobal(buf); }
        }
        if (targetId == null) throw new Exception("Nintendo Switch 2 not found");

        var dev = (IPortableDevice)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceFTM));
        var client = (IPortableDeviceValues)Activator.CreateInstance(Type.GetTypeFromCLSID(CLSID_PortableDeviceValues));
        client.SetStringValue(ref WPD_CLIENT_NAME, "ReforgedLogPull");
        client.SetUnsignedIntegerValue(ref WPD_CLIENT_MAJOR_VERSION, 1);
        client.SetUnsignedIntegerValue(ref WPD_CLIENT_MINOR_VERSION, 0);
        client.SetUnsignedIntegerValue(ref WPD_CLIENT_REVISION, 0);
        client.SetUnsignedIntegerValue(ref WPD_CLIENT_DESIRED_ACCESS, 0x80000000u); // GENERIC_READ
        dev.Open(targetId, client);
        try {
            IPortableDeviceContent content; dev.Content(out content);
            IPortableDeviceProperties props; content.Properties(out props);
            IPortableDeviceResources res; content.Transfer(out res);
            string sdId = FindChild(content, props, "DEVICE", "SD Card");
            if (sdId == null) throw new Exception("SD Card not found");
            string swId = FindChild(content, props, sdId, "switch");
            string refId = FindChild(content, props, swId, folder);
            if (refId == null) throw new Exception("switch/" + folder + " not found");
            PullLogsFrom(content, props, res, refId, "switch/" + folder, outDir);
            string saveId = FindChild(content, props, refId, "save");
            if (saveId != null) {
                string saveOut = Path.Combine(outDir, "save");
                Directory.CreateDirectory(saveOut);
                PullLogsFrom(content, props, res, saveId, "switch/" + folder + "/save", saveOut);
            }
            string atmoId = FindChild(content, props, sdId, "atmosphere");
            if (atmoId != null) {
                string crId = FindChild(content, props, atmoId, "crash_reports");
                if (crId != null) {
                    string crOut = Path.Combine(outDir, "crash_reports");
                    Directory.CreateDirectory(crOut);
                    Console.WriteLine("=== Listing atmosphere/crash_reports (latest) ===");
                    IEnumPortableDeviceObjectIDs en;
                    content.EnumObjects(0, crId, null, out en);
                    var ids = new string[64];
                    uint fetched;
                    string lastId = null, lastName = null;
                    while (en.Next(64, ids, out fetched) == 0 && fetched > 0) {
                        for (int i = 0; i < fetched; i++) {
                            ulong sz;
                            string n = GetObjName(props, ids[i], out sz);
                            if (n.EndsWith(".log", StringComparison.OrdinalIgnoreCase) && (lastName == null || string.CompareOrdinal(n, lastName) > 0)) {
                                lastName = n; lastId = ids[i];
                            }
                        }
                    }
                    if (lastId != null) {
                        string dst = Path.Combine(crOut, lastName);
                        DownloadFile(res, lastId, dst);
                        Console.WriteLine("  Latest crash report: " + lastName + " -> " + dst);
                    }
                }
            }
        } finally {
            dev.Close();
        }
    }
}
"@

[WpdPull]::Pull($OutDir, $Folder)
