$source = @'
using System.Runtime.InteropServices;

[StructLayout(LayoutKind.Sequential)]
public struct PERFORMANCE_INFORMATION
{
    public uint cb;
    public System.UIntPtr CommitTotal;
    public System.UIntPtr CommitLimit;
    public System.UIntPtr CommitPeak;
    public System.UIntPtr PhysicalTotal;
    public System.UIntPtr PhysicalAvailable;
    public System.UIntPtr SystemCache;
    public System.UIntPtr KernelTotal;
    public System.UIntPtr KernelPaged;
    public System.UIntPtr KernelNonpaged;
    public System.UIntPtr PageSize;
    public uint HandleCount;
    public uint ProcessCount;
    public uint ThreadCount;
}

public static class ThinLtoMemoryStatus
{
    [DllImport("psapi.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool GetPerformanceInfo(out PERFORMANCE_INFORMATION info, uint size);
}
'@

Add-Type -TypeDefinition $source
$size = [uint32][Runtime.InteropServices.Marshal]::SizeOf([type][PERFORMANCE_INFORMATION])
$info = New-Object PERFORMANCE_INFORMATION
if (-not [ThinLtoMemoryStatus]::GetPerformanceInfo([ref]$info, $size)) {
    exit 1
}
$limit = $info.CommitLimit.ToUInt64()
$used = $info.CommitTotal.ToUInt64()
if ($limit -le $used) {
    exit 1
}
$bytes = ($limit - $used) * $info.PageSize.ToUInt64()
[Console]::Out.WriteLine($bytes)
