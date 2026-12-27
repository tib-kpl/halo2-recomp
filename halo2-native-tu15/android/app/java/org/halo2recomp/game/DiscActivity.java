package org.halo2recomp.game;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.util.TypedValue;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

/* What the screens that copy from the player's own files share (VoicesActivity, MapsActivity): a title, a line about it,
 * a row of buttons, the progress bar, what is being done and what went wrong. */
abstract class DiscActivity extends Activity {
    TextView mStatus, mError;
    ProgressBar mBar;

    int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    TextView text(String s, float size, int color, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, size);
        t.setTextColor(color);
        if (bold) t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setPadding(0, dp(4), 0, dp(4));
        return t;
    }

    Button button(String s, Runnable r) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        b.setTextColor(Color.WHITE);
        android.graphics.drawable.StateListDrawable bg = new android.graphics.drawable.StateListDrawable();
        for (int on = 1; on >= 0; on--) {       /* the focused button stands out for a controller */
            GradientDrawable g = new GradientDrawable();
            g.setColor(on != 0 ? 0xFF2F7AD0 : 0xFF1E5AA0);
            g.setCornerRadius(dp(6));
            g.setStroke(dp(2), on != 0 ? Color.WHITE : 0xFF5AA0E6);
            bg.addState(on != 0 ? new int[] { android.R.attr.state_focused } : new int[0], g);
        }
        b.setBackground(bg);
        b.setPadding(dp(18), dp(10), dp(18), dp(10));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(6);
        lp.rightMargin = dp(10);
        b.setLayoutParams(lp);
        b.setOnClickListener(v -> r.run());
        return b;
    }

    /* builds the screen; the column it returns takes more below */
    LinearLayout build(String title, String about, Button... buttons) {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(28), dp(20), dp(28), dp(20));
        col.addView(text(title, 26, Color.WHITE, true));
        col.addView(text(about, 15, 0xFFC8D2E0, false));
        LinearLayout row = new LinearLayout(this);
        for (Button b : buttons) row.addView(b);
        android.widget.HorizontalScrollView hs = new android.widget.HorizontalScrollView(this);
        hs.setFocusable(false);
        hs.addView(row);
        col.addView(hs);
        mBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        mBar.setMax(1000);
        mBar.setVisibility(View.GONE);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(18));
        blp.topMargin = dp(12);
        col.addView(mBar, blp);
        mStatus = text("", 15, Color.WHITE, false);
        col.addView(mStatus);
        mError = text("", 15, 0xFFFF6E64, true);
        col.addView(mError);
        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(0xFF0A1428);
        sv.setFillViewport(true);
        sv.addView(col);
        setContentView(sv);
        return col;
    }
}
