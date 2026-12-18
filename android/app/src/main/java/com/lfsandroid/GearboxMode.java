package com.lfsandroid;

public enum GearboxMode {
    AUTO(0, "Automatic"),
    MANUAL(1, "Manual (Paddles)");

    public final int id;
    public final String label;

    GearboxMode(int id, String label) {
        this.id = id;
        this.label = label;
    }

    public static GearboxMode fromOrdinal(int ord) {
        GearboxMode[] vals = values();
        return (ord >= 0 && ord < vals.length) ? vals[ord] : AUTO;
    }
}
