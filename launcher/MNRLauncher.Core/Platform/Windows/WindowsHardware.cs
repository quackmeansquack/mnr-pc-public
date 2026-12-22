using System.Runtime.InteropServices;
using System.Runtime.Versioning;

namespace MNRLauncher.Core.Platform.Windows;

/// <summary>The graphics chips (DXGI) and the power state on Windows. Only reads; no power setting is changed.</summary>
[SupportedOSPlatform("windows")]
static partial class WindowsHardware
{
    [LibraryImport("dxgi.dll")] private static partial int CreateDXGIFactory1(in Guid iid, out nint factory);

    /// <summary>DXGI_ADAPTER_DESC1.</summary>
    [StructLayout(LayoutKind.Sequential)]
    unsafe struct AdapterDesc
    {
        public fixed char Description[128];
        public uint VendorId, DeviceId, SubSysId, Revision;
        public nuint DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
        public long Luid;
        public uint Flags;
    }

    /// <summary>The adapters in the system's order: the first is the one Direct3D uses when a program doesn't ask for one.</summary>
    public static unsafe List<GraphicsAdapter> Adapters()
    {
        var list = new List<GraphicsAdapter>();
        if (CreateDXGIFactory1(new Guid("770aae78-f26f-4dba-a829-253c83d1b387"), out var factory) < 0) return list;
        try
        {
            for (uint i = 0; i < 16; i++)
            {
                nint adapter;
                var enumAdapters1 = (delegate* unmanaged<nint, uint, nint*, int>)(*(void***)factory)[12];
                if (enumAdapters1(factory, i, &adapter) < 0) break;   // DXGI_ERROR_NOT_FOUND: that was the last one
                AdapterDesc d = default;
                var getDesc1 = (delegate* unmanaged<nint, AdapterDesc*, int>)(*(void***)adapter)[10];
                bool ok = getDesc1(adapter, &d) >= 0;
                Marshal.Release(adapter);
                if (!ok || (d.Flags & 2) != 0) continue;   // (DXGI_ADAPTER_FLAG_SOFTWARE)
                list.Add(new GraphicsAdapter(new string(d.Description).Trim(), (int)d.VendorId, (int)d.DeviceId, (long)d.DedicatedVideoMemory));
            }
        }
        finally { Marshal.Release(factory); }
        return list;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct SystemPowerStatus { public byte AcLine, BatteryFlag, BatteryPercent, SaverOn; public uint LifeTime, FullLifeTime; }
    [LibraryImport("kernel32.dll")] private static partial int GetSystemPowerStatus(out SystemPowerStatus status);
    [LibraryImport("powrprof.dll")] private static partial uint PowerGetActiveScheme(nint rootKey, out nint scheme);
    [LibraryImport("powrprof.dll")] private static partial uint PowerGetEffectiveOverlayScheme(out Guid scheme);
    [LibraryImport("kernel32.dll")] private static partial nint LocalFree(nint p);

    static readonly Guid PowerSaverPlan = new("a1841308-3541-4fab-bc81-f71556f20b4a"), BestEfficiency = new("961cc777-2547-4f9d-8174-7d86181b8a7a");

    /// <summary>On battery; battery saver, the "Power saver" plan or the "Best power efficiency" mode.</summary>
    public static PowerState Power()
    {
        bool battery = false, saving = false;
        if (GetSystemPowerStatus(out var st) != 0)
        {
            battery = st.AcLine == 0 && (st.BatteryFlag == 255 || (st.BatteryFlag & 128) == 0);   // (128: the PC has no battery)
            saving = st.SaverOn == 1;
        }
        if (PowerGetActiveScheme(0, out var p) == 0 && p != 0)
        {
            saving |= Marshal.PtrToStructure<Guid>(p) == PowerSaverPlan;
            LocalFree(p);
        }
        try { saving |= PowerGetEffectiveOverlayScheme(out var mode) == 0 && mode == BestEfficiency; }
        catch (EntryPointNotFoundException) { }   // before Windows 10 1709
        return new PowerState(battery, saving);
    }
}
