package io.github.dnfduelrecomp;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;

/**
 * Prepares the game once (its own process, ":import": the shader translator's runtime never shares the game's): writes
 * the base game the player picked with update 1.0.1 into Internal storage/DNF Duel (extract/romfs, exefs), then
 * extracts and translates its shaders into spirv (Importer, games/nier/import). Started by Launcher with the two
 * files' URIs and names.
 */
public class ImportActivity extends Activity {
    static final String EXTRA_BASE = "base", EXTRA_BASE_NAME = "base_name", EXTRA_UPDATE = "update",
            EXTRA_UPDATE_NAME = "update_name", EXTRA_ROMFS_DATA = "romfs_data_path", EXTRA_MAIN = "main_path";

    TextView status;
    ProgressBar bar;
    Button back;
    final Handler ui = new Handler(Looper.getMainLooper());
    volatile boolean running;

    String t(String spanish, String english) { return Lang.t(spanish, english); }

    int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Launcher.BACKGROUND);
        int pad = dp(32);
        root.setPadding(pad, pad, pad, pad);
        TextView title = new TextView(this);
        title.setText(t("Preparando el juego", "Preparing the game"));
        title.setTextColor(Launcher.PARCHMENT);
        title.setTextSize(28);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);
        TextView note = new TextView(this);
        note.setText(t("Solo hace falta una vez. Deja la app abierta hasta que termine: extrae los archivos del juego "
                        + "y prepara la caché de shaders (los shaders UE4 se traducen al vuelo).",
                "This is needed only once. Keep the app open until it finishes: it extracts the game files "
                        + "and initializes the shader cache (UE4 shaders are translated on the fly)."));
        note.setTextColor(Color.rgb(200, 200, 200));
        note.setTextSize(15);
        note.setPadding(0, dp(8), 0, dp(20));
        root.addView(note);
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        root.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(24)));
        status = new TextView(this);
        status.setTextColor(Color.WHITE);
        status.setTextSize(17);
        status.setPadding(0, dp(12), 0, dp(12));
        root.addView(status);
        back = new Button(this);
        back.setAllCaps(false);
        back.setTextSize(18);
        back.setText(t("Volver", "Back"));
        back.setVisibility(View.GONE);
        back.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                finish();
            }
        });
        root.addView(back);
        setContentView(root);
        start();
    }

    @Override
    public void onBackPressed() {
        if (!running) super.onBackPressed();
    }

    void start() {
        final String romfsDataPath = getIntent().getStringExtra(EXTRA_ROMFS_DATA);
        final String mainPath = getIntent().getStringExtra(EXTRA_MAIN);
        final boolean shadersOnly = romfsDataPath != null && mainPath != null;
        final String baseStr = getIntent().getStringExtra(EXTRA_BASE);
        final String updateStr = getIntent().getStringExtra(EXTRA_UPDATE);
        final Uri base = (shadersOnly || baseStr == null || baseStr.isEmpty()) ? null : Uri.parse(baseStr);
        final Uri update = (shadersOnly || updateStr == null || updateStr.isEmpty()) ? null : Uri.parse(updateStr);
        final String baseName = shadersOnly ? null : getIntent().getStringExtra(EXTRA_BASE_NAME);
        final String updateName = shadersOnly ? null : getIntent().getStringExtra(EXTRA_UPDATE_NAME);
        final File keys = shadersOnly ? null : Launcher.keysFile(this, "prod.keys");
        final File titleKeys = shadersOnly ? null : Launcher.keysFile(this, "title.keys");
        final File data = Launcher.dataDir(), work = new File(getCacheDir(), "import");
        running = true;
        status.setText(shadersOnly ? t("Traduciendo shaders…", "Translating shaders…")
                : t("Abriendo el juego…", "Opening the game…"));
        new Thread(new Runnable() {
            @Override
            public void run() {
                int rc;
                String error = "";
                try {
                    int jobs = Math.max(2, Runtime.getRuntime().availableProcessors());
                    data.mkdirs();
                    if (shadersOnly) {
                        rc = Importer.runShaders(romfsDataPath, mainPath, data.getPath(), work.getPath(), jobs);
                    } else {
                        try (ParcelFileDescriptor b = getContentResolver().openFileDescriptor(base, "r");
                             ParcelFileDescriptor u = update != null ? getContentResolver().openFileDescriptor(update, "r") : null) {
                            rc = Importer.run(b.getFd(), baseName, u != null ? u.getFd() : -1,
                                    updateName != null ? updateName : "", keys.getPath(),
                                    titleKeys.exists() ? titleKeys.getPath() : "", data.getPath(), work.getPath(), jobs);
                        }
                    }
                    if (rc != 0) error = Importer.error();
                } catch (Exception e) {
                    rc = 1;
                    error = String.valueOf(e.getMessage());
                }
                final int result = rc;
                final String message = error;
                ui.post(new Runnable() {
                    @Override
                    public void run() {
                        running = false;
                        back.setVisibility(View.VISIBLE);
                        if (result == 0) {
                            bar.setProgress(1000);
                            status.setText(t("Listo. Ya puedes jugar.", "Done. You can play now."));
                            setResult(RESULT_OK);
                        } else {
                            status.setText(t("No se pudo preparar el juego: ", "The game could not be prepared: ") + message);
                        }
                    }
                });
            }
        }).start();
        ui.postDelayed(new Runnable() {
            @Override
            public void run() {
                if (!running) return;
                int[] p = Importer.progress();
                int phase = p[0], done = p[1], total = Math.max(1, p[2]);
                // the bar: writing the game 0-60 %, extracting 60-62 %, translating 62-99 %, finishing to 100 %
                double share = (double) Math.min(done, total) / total;
                int value = phase <= 1 ? (int) (600 * share) : phase == 2 ? 600 + (int) (20 * share)
                        : phase == 3 ? 620 + (int) (370 * share) : 990;
                bar.setProgress(value);
                if (phase == 1 && p[2] > 0)
                    status.setText(Lang.f("Copiando el juego con su actualización (%d de %d MB)…",
                            "Writing the game with its update (%d of %d MB)…", done, total));
                else if (phase == 2)
                    status.setText(Lang.f("Extrayendo los shaders del juego (%d de %d)…", "Extracting the game's shaders (%d of %d)…",
                            done, total));
                else if (phase == 3)
                    status.setText(Lang.f("Traduciendo los shaders (%d de %d)…", "Translating the shaders (%d of %d)…", done,
                            total));
                else if (phase == 4)
                    status.setText(t("Terminando…", "Finishing…"));
                ui.postDelayed(this, 500);
            }
        }, 500);
    }
}
