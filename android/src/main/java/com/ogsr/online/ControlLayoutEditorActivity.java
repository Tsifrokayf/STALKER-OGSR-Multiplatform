package com.ogsr.online;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.os.Bundle;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import java.util.Map;

/**
 * Interactive drag-and-drop editor for the classic touch overlay layout.
 */
public class ControlLayoutEditorActivity extends Activity {

    private Map<String, TouchLayoutConfig.ControlPos> mLayout;
    private String mSelectedId = "fire";
    private EditorCanvas mCanvas;
    private SeekBar mScaleBar;
    private TextView mSelLabel;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        mLayout = TouchLayoutConfig.load(this);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(16, 18, 15));

        mCanvas = new EditorCanvas(this);
        root.addView(mCanvas, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(Color.argb(215, 22, 24, 20));
        bar.setPadding(20, 10, 20, 10);

        mSelLabel = new TextView(this);
        mSelLabel.setTextColor(Color.rgb(232, 198, 118));
        mSelLabel.setText("Кнопка: fire  ");
        bar.addView(mSelLabel);

        mScaleBar = new SeekBar(this);
        mScaleBar.setMax(140); // 0.40 .. 1.80
        mScaleBar.setProgress(85);
        LinearLayout.LayoutParams sbLp = new LinearLayout.LayoutParams(260, LinearLayout.LayoutParams.WRAP_CONTENT);
        bar.addView(mScaleBar, sbLp);
        mScaleBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                if (fromUser && mSelectedId != null && mLayout.containsKey(mSelectedId)) {
                    mLayout.get(mSelectedId).scale = 0.40f + progress / 100f;
                    mCanvas.invalidate();
                }
            }
            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
            @Override public void onStopTrackingTouch(SeekBar seekBar) {}
        });

        Button resetBtn = new Button(this);
        resetBtn.setText("Сброс");
        resetBtn.setOnClickListener(v -> {
            TouchLayoutConfig.reset(this);
            mLayout = TouchLayoutConfig.defaults();
            mCanvas.invalidate();
            Toast.makeText(this, "Раскладка сброшена", Toast.LENGTH_SHORT).show();
        });
        bar.addView(resetBtn);

        Button saveBtn = new Button(this);
        saveBtn.setText("Сохранить");
        saveBtn.setOnClickListener(v -> {
            TouchLayoutConfig.save(this, mLayout);
            Toast.makeText(this, "Раскладка сохранена", Toast.LENGTH_SHORT).show();
            finish();
        });
        bar.addView(saveBtn);

        FrameLayout.LayoutParams barLp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        root.addView(bar, barLp);

        setContentView(root);
    }

    private final class EditorCanvas extends View {
        private final Paint pFill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint pStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint pText = new Paint(Paint.ANTI_ALIAS_FLAG);
        private String draggingId = null;

        EditorCanvas(Context ctx) {
            super(ctx);
            pStroke.setStyle(Paint.Style.STROKE);
            pStroke.setStrokeWidth(3f);
            pText.setTextAlign(Paint.Align.CENTER);
            pText.setColor(Color.rgb(236, 226, 200));
        }

        @Override
        protected void onDraw(Canvas c) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            float baseR = Math.min(w, h) * 0.068f;

            for (Map.Entry<String, TouchLayoutConfig.ControlPos> e : mLayout.entrySet()) {
                String id = e.getKey();
                TouchLayoutConfig.ControlPos p = e.getValue();
                float cx = p.nx * w, cy = p.ny * h;
                float r = ("stick".equals(id) ? baseR * 1.95f : baseR) * p.scale;
                boolean sel = id.equals(mSelectedId);

                pFill.setColor(sel ? Color.argb(170, 214, 158, 52) : Color.argb(110, 48, 52, 42));
                pStroke.setColor(sel ? Color.rgb(250, 212, 102) : Color.rgb(180, 168, 132));
                c.drawCircle(cx, cy, r, pFill);
                c.drawCircle(cx, cy, r, pStroke);

                pText.setTextSize(Math.max(20f, r * 0.38f));
                c.drawText(id.toUpperCase(), cx, cy + pText.getTextSize() * 0.35f, pText);
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent ev) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return false;
            float baseR = Math.min(w, h) * 0.068f;
            float x = ev.getX(), y = ev.getY();

            switch (ev.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    draggingId = null;
                    for (Map.Entry<String, TouchLayoutConfig.ControlPos> e : mLayout.entrySet()) {
                        TouchLayoutConfig.ControlPos p = e.getValue();
                        float r = ("stick".equals(e.getKey()) ? baseR * 1.95f : baseR) * p.scale * 1.2f;
                        if (Math.hypot(x - p.nx * w, y - p.ny * h) <= r) {
                            draggingId = e.getKey();
                            mSelectedId = draggingId;
                            mSelLabel.setText("Кнопка: " + mSelectedId + "  ");
                            mScaleBar.setProgress(Math.max(0, Math.min(140, (int) ((p.scale - 0.40f) * 100f))));
                            invalidate();
                            return true;
                        }
                    }
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (draggingId != null && mLayout.containsKey(draggingId)) {
                        TouchLayoutConfig.ControlPos p = mLayout.get(draggingId);
                        p.nx = Math.max(0.03f, Math.min(0.97f, x / w));
                        p.ny = Math.max(0.05f, Math.min(0.95f, y / h));
                        invalidate();
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    draggingId = null;
                    return true;
            }
            return true;
        }
    }
}
