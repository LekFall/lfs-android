package com.lfsandroid;

public enum SteeringMode {
    WHEEL("Touch Wheel", "Wheel"),
    SLIDER("Analog Slider", "Slider"),
    TILT("Tilt / Gyro", "Tilt"),
    BUTTONS("Left / Right", "Buttons");

    public final String label;
    public final String shortLabel;

    SteeringMode(String label, String shortLabel) {
        this.label = label;
        this.shortLabel = shortLabel;
    }

    public static SteeringMode fromOrdinal(int ord) {
        SteeringMode[] vals = values();
        return (ord >= 0 && ord < vals.length) ? vals[ord] : WHEEL;
    }
}
