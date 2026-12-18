package com.lfsandroid;

public enum ControlLayout {
    STANDARD("Steer Left • Pedals Right"),
    MIRRORED("Pedals Left • Steer Right"),
    RAISED("Raised (Gesture Bar Safe)");

    public final String label;

    ControlLayout(String label) {
        this.label = label;
    }

    public static ControlLayout fromOrdinal(int ord) {
        ControlLayout[] vals = values();
        return (ord >= 0 && ord < vals.length) ? vals[ord] : STANDARD;
    }
}
