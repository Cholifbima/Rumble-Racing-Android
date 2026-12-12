package com.rumble.port;

import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Build;
import android.view.InputDevice;

// The gamepad's own motion sensor (DualShock 4, DualSense, Switch Pro and others Android 12+ knows), for steering by tilting it.
// The game reads x, y, z and count from native code; nothing here calls back.
public final class PadSensor implements SensorEventListener {
    public static volatile float x, y, z;
    public static volatile int count;
    private static PadSensor listener;
    private static SensorManager manager;
    private static int device = -1;

    // Returns the gamepad's name when one with a motion sensor is found and listened to, else null.
    public static synchronized String start() {
        if (Build.VERSION.SDK_INT < 31) return null;
        if (listener != null && InputDevice.getDevice(device) != null) return InputDevice.getDevice(device).getName();
        stop();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d == null || d.isVirtual()) continue;
            int sources = d.getSources();
            if ((sources & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD && (sources & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK) continue;
            SensorManager m = d.getSensorManager();
            Sensor s = m == null ? null : m.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
            if (s == null) continue;
            PadSensor l = new PadSensor();
            if (!m.registerListener(l, s, SensorManager.SENSOR_DELAY_GAME)) continue;
            listener = l; manager = m; device = id;
            return d.getName();
        }
        return null;
    }

    public static synchronized void stop() {
        if (manager != null && listener != null) manager.unregisterListener(listener);
        manager = null; listener = null; device = -1;
    }

    @Override public void onSensorChanged(SensorEvent e) {
        x = e.values[0]; y = e.values[1]; z = e.values[2]; count++;
    }

    @Override public void onAccuracyChanged(Sensor s, int accuracy) {}
}
