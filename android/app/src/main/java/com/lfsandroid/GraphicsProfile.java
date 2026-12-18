package com.lfsandroid;

public enum GraphicsProfile {
    PERFORMANCE(0, "Performance", "640x480 • Max FPS", 640, 480),
    BALANCED(1, "Balanced", "854x480 • Crisp + Fast", 854, 480),
    QUALITY(2, "Quality", "1280x720 • Full Detail", 1280, 720);

    public final int id;
    public final String title;
    public final String subtitle;
    public final int width;
    public final int height;

    GraphicsProfile(int id, String title, String subtitle, int width, int height) {
        this.id = id;
        this.title = title;
        this.subtitle = subtitle;
        this.width = width;
        this.height = height;
    }

    public static GraphicsProfile fromOrdinal(int ord) {
        GraphicsProfile[] vals = values();
        return (ord >= 0 && ord < vals.length) ? vals[ord] : BALANCED;
    }
}
