package com.ogsr.online;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

import org.libsdl.app.SDLActivity;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * Classic customizable on-screen touch control overlay for OGSR Android.
 * Adapted for SDL2 2.30.x native keyboard/mouse forwarding (inspired by lesad710/openxray-android).
 */
public class TouchOverlayView extends View {

    public static final class Btn {
        public final String id;
        public final String label;
        public final int keyCode; // Android KeyEvent KEYCODE_* (0 for mouse)
        public final int mouseButton; // 1 = LMB, 2 = RMB
        public final boolean toggle;
        public final int accentColor;
        public float cx, cy, radius;
        public int pointerId = -1;
        public boolean pressed = false;
        public boolean toggled = false;

        public Btn(String id, String label, int keyCode, int mouseButton, boolean toggle, int accentColor) {
            this.id = id;
            this.label = label;
            this.keyCode = keyCode;
            this.mouseButton = mouseButton;
            this.toggle = toggle;
            this.accentColor = accentColor;
        }

        public boolean hit(float x, float y) {
            float dx = x - cx, dy = y - cy;
            float r = radius * 1.15f;
            return dx * dx + dy * dy <= r * r;
        }
    }

    private final List<Btn> mButtons = new ArrayList<>();
    private final Paint mFill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mText = new Paint(Paint.ANTI_ALIAS_FLAG);

    private Map<String, TouchLayoutConfig.ControlPos> mLayout;
    private float mOpacity = 0.65f;
    private float mLookSens = 1.2f;

    // Virtual left stick (WASD + sprint when pushed past outer ring)
    private float mStickBaseX, mStickBaseY, mStickRadius;
    private float mStickKnobX, mStickKnobY;
    private int mStickPointerId = -1;
    private boolean mKeyW, mKeyS, mKeyA, mKeyD, mKeySprint;

    // Right-side camera look drag + sub-pixel remainder accumulator (SDL_androidmouse casts dx/dy to int)
    private int mLookPointerId = -1;
    private float mLookLastX, mLookLastY;
    private float mLookRemX = 0f, mLookRemY = 0f;
    private float mFireLastX, mFireLastY;

    // Bitmask of currently pressed Android mouse buttons (MotionEvent.BUTTON_PRIMARY=1, BUTTON_SECONDARY=2)
    private int mMouseButtonMask = 0;

    // Toggle to let touches pass through to RmlUi menus / inventory / PDA
    private boolean mControlsEnabled = true;
    private float mToggleLeft, mToggleTop, mToggleRight, mToggleBottom;

    public TouchOverlayView(Context ctx) {
        super(ctx);
        mLayout = TouchLayoutConfig.load(ctx);
        mOpacity = TouchLayoutConfig.getOpacity(ctx);
        mLookSens = TouchLayoutConfig.getLookSens(ctx);

        mStroke.setStyle(Paint.Style.STROKE);
        mStroke.setStrokeWidth(3f);
        mText.setColor(Color.rgb(235, 224, 196));
        mText.setTextAlign(Paint.Align.CENTER);
        mText.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));

        initButtons();
    }

    private void initButtons() {
        mButtons.clear();
        mButtons.add(new Btn("fire",   "FIRE",  0, 1, false, Color.rgb(220, 80, 56)));
        mButtons.add(new Btn("aim",    "AIM",   0, 2, true,  Color.rgb(228, 176, 68)));
        mButtons.add(new Btn("reload", "R",     KeyEvent.KEYCODE_R, 0, false, Color.rgb(190, 176, 138)));
        mButtons.add(new Btn("use",    "F",     KeyEvent.KEYCODE_F, 0, false, Color.rgb(122, 198, 114)));
        mButtons.add(new Btn("jump",   "JMP",   KeyEvent.KEYCODE_SPACE, 0, false, Color.rgb(180, 172, 146)));
        mButtons.add(new Btn("crouch", "C",     KeyEvent.KEYCODE_CTRL_LEFT, 0, true, Color.rgb(170, 162, 136)));
        mButtons.add(new Btn("sprint", "RUN",   KeyEvent.KEYCODE_X, 0, true, Color.rgb(120, 176, 214)));
        mButtons.add(new Btn("inv",    "INV",   KeyEvent.KEYCODE_I, 0, false, Color.rgb(208, 180, 110)));
        mButtons.add(new Btn("pda",    "PDA",   KeyEvent.KEYCODE_P, 0, false, Color.rgb(128, 188, 212)));
        mButtons.add(new Btn("esc",    "II",    KeyEvent.KEYCODE_ESCAPE, 0, false, Color.rgb(208, 192, 150)));
        mButtons.add(new Btn("torch",  "L",     KeyEvent.KEYCODE_L, 0, false, Color.rgb(230, 212, 120)));
        mButtons.add(new Btn("wpn1",   "1",     KeyEvent.KEYCODE_1, 0, false, Color.rgb(186, 176, 146)));
        mButtons.add(new Btn("wpn2",   "2",     KeyEvent.KEYCODE_2, 0, false, Color.rgb(186, 176, 146)));
        mButtons.add(new Btn("wpn3",   "3",     KeyEvent.KEYCODE_3, 0, false, Color.rgb(186, 176, 146)));
        mButtons.add(new Btn("lean_l", "Q",     KeyEvent.KEYCODE_Q, 0, false, Color.rgb(164, 156, 132)));
        mButtons.add(new Btn("lean_r", "E",     KeyEvent.KEYCODE_E, 0, false, Color.rgb(164, 156, 132)));
        mButtons.add(new Btn("qsave",  "F6",    KeyEvent.KEYCODE_F6, 0, false, Color.rgb(138, 196, 146)));
    }

    public void reloadConfig() {
        mLayout = TouchLayoutConfig.load(getContext());
        mOpacity = TouchLayoutConfig.getOpacity(getContext());
        mLookSens = TouchLayoutConfig.getLookSens(getContext());
        layoutControls(getWidth(), getHeight());
        invalidate();
    }

    public void setControlsVisible(boolean visible) {
        mControlsEnabled = visible;
        invalidate();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        layoutControls(w, h);
    }

    private void layoutControls(int w, int h) {
        if (w <= 0 || h <= 0) return;
        float baseR = Math.min(w, h) * 0.068f;
        float chipW = baseR * 2.5f;
        float chipH = baseR * 0.85f;
        mToggleLeft = w * 0.5f - chipW * 0.5f;
        mToggleTop = Math.max(8f, h * 0.015f);
        mToggleRight = mToggleLeft + chipW;
        mToggleBottom = mToggleTop + chipH;

        TouchLayoutConfig.ControlPos sp = mLayout.get("stick");
        if (sp == null) sp = new TouchLayoutConfig.ControlPos(0.14f, 0.72f, 1.0f);
        mStickBaseX = sp.nx * w;
        mStickBaseY = sp.ny * h;
        mStickRadius = baseR * 1.95f * sp.scale;
        mStickKnobX = mStickBaseX;
        mStickKnobY = mStickBaseY;

        for (Btn b : mButtons) {
            TouchLayoutConfig.ControlPos cp = mLayout.get(b.id);
            if (cp == null) cp = new TouchLayoutConfig.ControlPos(0.5f, 0.5f, 1.0f);
            b.cx = cp.nx * w;
            b.cy = cp.ny * h;
            b.radius = baseR * cp.scale;
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        int alpha = Math.max(30, Math.min(255, (int) (mOpacity * 255f)));

        // Always draw compact top-center toggle chip ("HUD" / "UI") so player can tap RmlUi menus freely
        float rChip = (mToggleBottom - mToggleTop) * 0.45f;
        mFill.setColor(mControlsEnabled ? Color.argb(alpha / 2, 24, 28, 22) : Color.argb(200, 196, 144, 48));
        mStroke.setColor(Color.argb(Math.min(255, alpha + 40), 214, 196, 152));
        canvas.drawRoundRect(mToggleLeft, mToggleTop, mToggleRight, mToggleBottom, rChip, rChip, mFill);
        canvas.drawRoundRect(mToggleLeft, mToggleTop, mToggleRight, mToggleBottom, rChip, rChip, mStroke);
        mText.setTextSize((mToggleBottom - mToggleTop) * 0.52f);
        mText.setColor(mControlsEnabled ? Color.argb(Math.min(255, alpha + 60), 232, 222, 194) : Color.rgb(18, 18, 14));
        Paint.FontMetrics chipFm = mText.getFontMetrics();
        float chipCy = (mToggleTop + mToggleBottom) * 0.5f;
        canvas.drawText(mControlsEnabled ? "HUD ON" : "UI MODE", (mToggleLeft + mToggleRight) * 0.5f,
                chipCy - (chipFm.ascent + chipFm.descent) * 0.5f, mText);

        if (!mControlsEnabled) return;

        // Draw virtual stick
        mFill.setColor(Color.argb(alpha / 3, 20, 22, 18));
        mStroke.setColor(Color.argb(alpha, 214, 196, 152));
        canvas.drawCircle(mStickBaseX, mStickBaseY, mStickRadius, mFill);
        canvas.drawCircle(mStickBaseX, mStickBaseY, mStickRadius, mStroke);

        mFill.setColor(Color.argb((int) (alpha * 0.85f), 214, 196, 152));
        canvas.drawCircle(mStickKnobX, mStickKnobY, mStickRadius * 0.36f, mFill);

        // Draw buttons
        for (Btn b : mButtons) {
            boolean active = b.pressed || b.toggled;
            int bgA = active ? Math.min(240, alpha + 70) : (alpha / 2);
            mFill.setColor(active
                    ? Color.argb(bgA, Color.red(b.accentColor), Color.green(b.accentColor), Color.blue(b.accentColor))
                    : Color.argb(bgA, 18, 20, 16));
            mStroke.setColor(Color.argb(alpha, Color.red(b.accentColor), Color.green(b.accentColor), Color.blue(b.accentColor)));
            canvas.drawCircle(b.cx, b.cy, b.radius, mFill);
            canvas.drawCircle(b.cx, b.cy, b.radius, mStroke);

            mText.setTextSize(b.radius * 0.56f);
            mText.setColor(active ? Color.rgb(18, 18, 14) : Color.argb(Math.min(255, alpha + 60), 238, 228, 202));
            Paint.FontMetrics fm = mText.getFontMetrics();
            float textY = b.cy - (fm.ascent + fm.descent) * 0.5f;
            canvas.drawText(b.label, b.cx, textY, mText);
        }
    }

    private boolean hitToggleChip(float x, float y) {
        float pad = 12f;
        return x >= mToggleLeft - pad && x <= mToggleRight + pad
                && y >= mToggleTop - pad && y <= mToggleBottom + pad;
    }

    private void releaseAllInputs() {
        mStickPointerId = -1;
        mLookPointerId = -1;
        mStickKnobX = mStickBaseX;
        mStickKnobY = mStickBaseY;
        setKeyState(KeyEvent.KEYCODE_W, false, 0);
        setKeyState(KeyEvent.KEYCODE_S, false, 1);
        setKeyState(KeyEvent.KEYCODE_A, false, 2);
        setKeyState(KeyEvent.KEYCODE_D, false, 3);
        setKeyState(KeyEvent.KEYCODE_X, false, 4);
        for (Btn b : mButtons) {
            boolean wasActive = b.pressed || b.toggled;
            b.pointerId = -1;
            b.pressed = false;
            b.toggled = false;
            if (wasActive) dispatchBtn(b, false);
        }
    }

    private void sendLookDelta(float dx, float dy) {
        mLookRemX += dx * mLookSens;
        mLookRemY += dy * mLookSens;
        int ix = (int) mLookRemX;
        int iy = (int) mLookRemY;
        if (ix != 0 || iy != 0) {
            mLookRemX -= ix;
            mLookRemY -= iy;
            SDLActivity.onNativeMouse(mMouseButtonMask, MotionEvent.ACTION_MOVE, ix, iy, true);
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        int action = ev.getActionMasked();
        int idx = ev.getActionIndex();
        int pid = ev.getPointerId(idx);

        if (action == MotionEvent.ACTION_DOWN) {
            float x = ev.getX(idx);
            float y = ev.getY(idx);
            if (hitToggleChip(x, y)) {
                mControlsEnabled = !mControlsEnabled;
                if (!mControlsEnabled) {
                    releaseAllInputs();
                }
                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                invalidate();
                return true;
            }
            if (!mControlsEnabled) {
                return false; // Pass touches straight through to SDLSurface for menus/inventory
            }
        }

        if (!mControlsEnabled) return false;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float x = ev.getX(idx);
                float y = ev.getY(idx);

                // 1. Check buttons first
                for (Btn b : mButtons) {
                    if (b.hit(x, y)) {
                        b.pointerId = pid;
                        b.pressed = true;
                        if ("fire".equals(b.id)) {
                            mFireLastX = x;
                            mFireLastY = y;
                        }
                        performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                        if (b.toggle) {
                            b.toggled = !b.toggled;
                            dispatchBtn(b, b.toggled);
                        } else {
                            dispatchBtn(b, true);
                        }
                        invalidate();
                        return true;
                    }
                }

                // 2. Left side stick
                if (mStickPointerId == -1 && x < getWidth() * 0.42f && y > getHeight() * 0.28f) {
                    mStickPointerId = pid;
                    updateStick(x, y);
                    invalidate();
                    return true;
                }

                // 3. Right side camera look
                if (mLookPointerId == -1) {
                    mLookPointerId = pid;
                    mLookLastX = x;
                    mLookLastY = y;
                    return true;
                }
                return true;
            }

            case MotionEvent.ACTION_MOVE: {
                for (int i = 0; i < ev.getPointerCount(); i++) {
                    int p = ev.getPointerId(i);
                    float x = ev.getX(i);
                    float y = ev.getY(i);
                    if (p == mStickPointerId) {
                        updateStick(x, y);
                        invalidate();
                    } else if (p == mLookPointerId) {
                        float dx = x - mLookLastX;
                        float dy = y - mLookLastY;
                        mLookLastX = x;
                        mLookLastY = y;
                        sendLookDelta(dx, dy);
                    } else {
                        // Also allow dragging while holding FIRE to aim smoothly
                        for (Btn b : mButtons) {
                            if (b.pointerId == p && "fire".equals(b.id)) {
                                float dx = x - mFireLastX;
                                float dy = y - mFireLastY;
                                mFireLastX = x;
                                mFireLastY = y;
                                sendLookDelta(dx, dy);
                            }
                        }
                    }
                }
                return true;
            }

            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL: {
                if (pid == mStickPointerId || action == MotionEvent.ACTION_CANCEL) {
                    mStickPointerId = -1;
                    mStickKnobX = mStickBaseX;
                    mStickKnobY = mStickBaseY;
                    setKeyState(KeyEvent.KEYCODE_W, false, 0);
                    setKeyState(KeyEvent.KEYCODE_S, false, 1);
                    setKeyState(KeyEvent.KEYCODE_A, false, 2);
                    setKeyState(KeyEvent.KEYCODE_D, false, 3);
                    setKeyState(KeyEvent.KEYCODE_X, false, 4);
                    invalidate();
                }
                if (pid == mLookPointerId || action == MotionEvent.ACTION_CANCEL) {
                    mLookPointerId = -1;
                }
                for (Btn b : mButtons) {
                    if (b.pointerId == pid || action == MotionEvent.ACTION_CANCEL) {
                        b.pointerId = -1;
                        b.pressed = false;
                        if (!b.toggle) {
                            dispatchBtn(b, false);
                        }
                        invalidate();
                    }
                }
                return true;
            }
        }
        return super.onTouchEvent(ev);
    }

    private void updateStick(float x, float y) {
        float dx = x - mStickBaseX;
        float dy = y - mStickBaseY;
        float dist = (float) Math.hypot(dx, dy);
        float maxR = mStickRadius;
        if (dist > maxR) {
            mStickKnobX = mStickBaseX + dx / dist * maxR;
            mStickKnobY = mStickBaseY + dy / dist * maxR;
        } else {
            mStickKnobX = x;
            mStickKnobY = y;
        }
        float nx = maxR > 0 ? dx / maxR : 0f;
        float ny = maxR > 0 ? dy / maxR : 0f;
        float dead = 0.24f;
        setKeyState(KeyEvent.KEYCODE_W, ny < -dead, 0);
        setKeyState(KeyEvent.KEYCODE_S, ny >  dead, 1);
        setKeyState(KeyEvent.KEYCODE_A, nx < -dead, 2);
        setKeyState(KeyEvent.KEYCODE_D, nx >  dead, 3);
        setKeyState(KeyEvent.KEYCODE_X, ny < -1.15f, 4);
    }

    private void setKeyState(int keyCode, boolean down, int slot) {
        boolean prev;
        switch (slot) {
            case 0: prev = mKeyW; mKeyW = down; break;
            case 1: prev = mKeyS; mKeyS = down; break;
            case 2: prev = mKeyA; mKeyA = down; break;
            case 3: prev = mKeyD; mKeyD = down; break;
            default: prev = mKeySprint; mKeySprint = down; break;
        }
        if (prev != down) {
            if (down) SDLActivity.onNativeKeyDown(keyCode);
            else      SDLActivity.onNativeKeyUp(keyCode);
        }
    }

    private void dispatchBtn(Btn b, boolean down) {
        if (b.mouseButton > 0) {
            if (down) {
                mMouseButtonMask |= b.mouseButton;
                SDLActivity.onNativeMouse(mMouseButtonMask, MotionEvent.ACTION_DOWN, 0f, 0f, true);
            } else {
                mMouseButtonMask &= ~b.mouseButton;
                SDLActivity.onNativeMouse(mMouseButtonMask, MotionEvent.ACTION_UP, 0f, 0f, true);
            }
        } else if (b.keyCode != 0) {
            if (down) SDLActivity.onNativeKeyDown(b.keyCode);
            else      SDLActivity.onNativeKeyUp(b.keyCode);
        }
    }
}
