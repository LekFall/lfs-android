package com.lfsandroid;

public final class DeviceHardwareInfo {
    public final String socName;
    public final String gpuRenderer;
    public final int maxTextureSize;
    public final long totalRamMb;
    public final int cpuCores;
    public final int maxCoreMhz;
    public final GpuTier gpuTier;
    public final GraphicsProfile recommendedProfile;
    public final String summaryLine;

    public DeviceHardwareInfo(
            String socName,
            String gpuRenderer,
            int maxTextureSize,
            long totalRamMb,
            int cpuCores,
            int maxCoreMhz,
            GpuTier gpuTier,
            GraphicsProfile recommendedProfile,
            String summaryLine
    ) {
        this.socName = socName;
        this.gpuRenderer = gpuRenderer;
        this.maxTextureSize = maxTextureSize;
        this.totalRamMb = totalRamMb;
        this.cpuCores = cpuCores;
        this.maxCoreMhz = maxCoreMhz;
        this.gpuTier = gpuTier;
        this.recommendedProfile = recommendedProfile;
        this.summaryLine = summaryLine;
    }
}
