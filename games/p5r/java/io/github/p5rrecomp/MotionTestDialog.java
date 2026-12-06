package io.github.p5rrecomp;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.content.DialogInterface;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.view.Gravity;
import android.view.Surface;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.Locale;

final class MotionTestDialog {
    private MotionTestDialog() {}

    static Dialog show(final Activity activity, final boolean controllerFrame, final Runnable onDismiss) {
        final Dialog dialog = new Dialog(activity);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);

        Window window = dialog.getWindow();
        if (window != null) {
            window.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            window.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            WindowManager.LayoutParams attrs = window.getAttributes();
            attrs.dimAmount = 0.72f;
            window.setAttributes(attrs);
        }

        P5Views.DialogFrameLayout frame = new P5Views.DialogFrameLayout(activity);
        int contentWidth = Math.min(P5Theme.dpx(activity, 470),
                activity.getResources().getDisplayMetrics().widthPixels - P5Theme.dpx(activity, 96));
        P5Views.SectionHeaderView header = new P5Views.SectionHeaderView(activity,
                Lang.t("Prueba de giroscopio", "Gyroscope Test"), "");
        frame.addView(header, new LinearLayout.LayoutParams(contentWidth, P5Theme.dpx(activity, 42)));

        final TextView mode = addValue(frame, contentWidth, Lang.t("Marco", "Frame"));
        final TextView status = addValue(frame, contentWidth, Lang.t("Estado", "Status"));
        final String gyroRawLabel = Lang.t("Giroscopio del dispositivo (rad/s)", "Device gyroscope (rad/s)");
        final String gyroMappedLabel = Lang.t("Giroscopio del juego (vueltas/s)", "Game gyroscope (turns/s)");
        final String accelRawLabel = Lang.t("Acelerómetro del dispositivo (m/s²)", "Device accelerometer (m/s²)");
        final String accelMappedLabel = Lang.t("Aceleración del juego (G)", "Game acceleration (G)");
        final TextView gyroRaw = addValue(frame, contentWidth, gyroRawLabel);
        final TextView gyroMapped = addValue(frame, contentWidth, gyroMappedLabel);
        final TextView accelRaw = addValue(frame, contentWidth, accelRawLabel);
        final TextView accelMapped = addValue(frame, contentWidth, accelMappedLabel);

        mode.setText(Lang.t("Esperado: ", "Selected: ")
                + (controllerFrame ? Lang.t("Mando", "Controller") : Lang.t("Pantalla", "Screen"))
                + " · " + Lang.t("rotación de pantalla", "display rotation"));
        gyroRaw.setText(gyroRawLabel + ": " + Lang.t("esperando…", "waiting…"));
        gyroMapped.setText(gyroMappedLabel + ": " + Lang.t("esperando…", "waiting…"));
        accelRaw.setText(accelRawLabel + ": " + Lang.t("esperando…", "waiting…"));
        accelMapped.setText(accelMappedLabel + ": " + Lang.t("esperando…", "waiting…"));

        final SensorManager sensors = (SensorManager) activity.getSystemService(Context.SENSOR_SERVICE);
        final Sensor gyro = sensors == null ? null : sensors.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        final Sensor accelerometer = sensors == null ? null : sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
        if (sensors == null || gyro == null || accelerometer == null) {
            status.setText(Lang.t(
                    "Se necesitan giroscopio y acelerómetro. " + (gyro == null ? "Giroscopio no disponible. " : "")
                            + (accelerometer == null ? "Acelerómetro no disponible." : ""),
                    "A gyroscope and accelerometer are required. " + (gyro == null ? "Gyroscope unavailable. " : "")
                            + (accelerometer == null ? "Accelerometer unavailable." : "")));
        } else {
            status.setText(Lang.t("Sensores detectados; esperando lecturas…", "Sensors found; waiting for readings…"));
        }

        final SensorEventListener listener = new SensorEventListener() {
            private boolean gotGyro;
            private boolean gotAccel;

            @Override
            public void onSensorChanged(SensorEvent event) {
                if (event.values == null || event.values.length < 3) return;
                int rotation = activity.getWindowManager().getDefaultDisplay().getRotation();
                float[] screen = mapToScreen(event.values[0], event.values[1], event.values[2], rotation);
                mode.setText(Lang.t("Marco: ", "Frame: ")
                        + (controllerFrame ? Lang.t("Mando", "Controller") : Lang.t("Pantalla", "Screen"))
                        + " · " + Lang.t("rotación: ", "rotation: ") + rotationName(rotation));
                if (event.sensor.getType() == Sensor.TYPE_GYROSCOPE) {
                    gotGyro = true;
                    float[] mapped = mapToSwitchFrame(screen, controllerFrame, false);
                    gyroRaw.setText(gyroRawLabel + ": " + vector(event.values));
                    gyroMapped.setText(gyroMappedLabel + ": " + vector(mapped));
                } else if (event.sensor.getType() == Sensor.TYPE_ACCELEROMETER) {
                    gotAccel = true;
                    float[] mapped = mapToSwitchFrame(screen, controllerFrame, true);
                    accelRaw.setText(accelRawLabel + ": " + vector(event.values));
                    accelMapped.setText(accelMappedLabel + ": " + vector(mapped));
                }
                status.setText(Lang.t("Giroscopio: " + (gotGyro ? "activo" : "esperando")
                                + " · acelerómetro: " + (gotAccel ? "activo" : "esperando"),
                        "Gyroscope: " + (gotGyro ? "live" : "waiting")
                                + " · accelerometer: " + (gotAccel ? "live" : "waiting")));
            }

            @Override
            public void onAccuracyChanged(Sensor sensor, int accuracy) {}
        };

        P5Views.SlashButton close = new P5Views.SlashButton(activity, Lang.t("CERRAR", "CLOSE"), true, 40);
        close.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                dialog.dismiss();
            }
        });
        LinearLayout actions = new LinearLayout(activity);
        actions.setGravity(Gravity.END);
        actions.addView(close, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, P5Theme.dpx(activity, 40)));
        frame.addView(actions, new LinearLayout.LayoutParams(contentWidth, LinearLayout.LayoutParams.WRAP_CONTENT));

        dialog.setOnDismissListener(new DialogInterface.OnDismissListener() {
            @Override
            public void onDismiss(DialogInterface d) {
                if (sensors != null) sensors.unregisterListener(listener);
                if (onDismiss != null) onDismiss.run();
            }
        });
        dialog.setContentView(frame);
        dialog.show();
        if (window != null) {
            window.setLayout(contentWidth + P5Theme.dpx(activity, 48), WindowManager.LayoutParams.WRAP_CONTENT);
        }
        frame.playPopIn();

        if (sensors != null && gyro != null && accelerometer != null) {
            boolean gyroStarted = sensors.registerListener(listener, gyro, 10_000);
            boolean accelStarted = sensors.registerListener(listener, accelerometer, 10_000);
            if (!gyroStarted || !accelStarted) {
                status.setText(Lang.t(
                        "No se pudieron iniciar todos los sensores. Giroscopio: " + (gyroStarted ? "activo" : "falló")
                                + " · acelerómetro: " + (accelStarted ? "activo" : "falló"),
                        "Could not start all sensors. Gyroscope: " + (gyroStarted ? "live" : "failed")
                                + " · accelerometer: " + (accelStarted ? "live" : "failed")));
            }
        }
        return dialog;
    }

    private static TextView addValue(LinearLayout parent, int width, String label) {
        TextView value = new TextView(parent.getContext());
        value.setText(label + ": —");
        value.setTextColor(P5Theme.PAPER_WHITE);
        value.setTypeface(P5Theme.monoBold());
        value.setTextSize(12);
        value.setLineSpacing(P5Theme.dp(parent.getContext(), 2), 1f);
        value.setPadding(P5Theme.dpx(parent.getContext(), 4), P5Theme.dpx(parent.getContext(), 5),
                P5Theme.dpx(parent.getContext(), 4), P5Theme.dpx(parent.getContext(), 5));
        parent.addView(value, new LinearLayout.LayoutParams(width, LinearLayout.LayoutParams.WRAP_CONTENT));
        return value;
    }

    private static float[] mapToScreen(float x, float y, float z, int rotation) {
        switch (rotation) {
            case Surface.ROTATION_90: return new float[] {-y, x, z};
            case Surface.ROTATION_180: return new float[] {-x, -y, z};
            case Surface.ROTATION_270: return new float[] {y, -x, z};
            default: return new float[] {x, y, z};
        }
    }

    private static float[] mapToSwitchFrame(float[] screen, boolean controllerFrame, boolean acceleration) {
        float[] result = controllerFrame
                ? new float[] {screen[0], -screen[2], screen[1]}
                : new float[] {screen[0], screen[1], screen[2]};
        float scale = acceleration ? -1.0f / 9.80665f : 1.0f / (2.0f * (float) Math.PI);
        for (int i = 0; i < result.length; i++) result[i] *= scale;
        return result;
    }

    private static String vector(float[] values) {
        return String.format(Locale.ROOT, "(%+.3f, %+.3f, %+.3f)", values[0], values[1], values[2]);
    }

    private static String rotationName(int rotation) {
        switch (rotation) {
            case Surface.ROTATION_90: return "90°";
            case Surface.ROTATION_180: return "180°";
            case Surface.ROTATION_270: return "270°";
            default: return "0°";
        }
    }
}
