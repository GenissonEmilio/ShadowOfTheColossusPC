package com.genisson.sotc;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Collections;
import java.util.Locale;
import java.util.Map;

final class AchievementInstrumentation {
    private static final String CHANNEL_EXTRA = NativeGameActivity.EXTRA_RECOMP_SESSION;
    private static final String TEST_KEY = "0123456789abcdef0123456789abcdef";
    private static final String CHANNEL = "tcp:65535:" + TEST_KEY;
    private static final String REPLACEMENT_CHANNEL = "tcp:1:" + TEST_KEY;

    static Intent launcherIntent(Context context) {
        return new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER)
                .setClass(context, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                .putExtra("RECOMPLAUNCHER", "1").putExtra(CHANNEL_EXTRA, CHANNEL)
                .putExtra("disc", "/caller-selected-disc")
                .putExtra(GraphicsRenderer.EXTRA_RENDERER, -1)
                .putExtra(LauncherLanguage.EXTRA_LANGUAGE, "invalid");
    }

    static void verify(MainActivity activity) {
        verifyLauncherChannel(activity);
        try {
            verifyFixture(activity);
        } catch (IOException error) {
            throw new AssertionError("could not create isolated achievement fixture", error);
        }
    }

    private static void verifyLauncherChannel(MainActivity activity) {
        try {
            PackageManager manager = activity.getPackageManager();
            ActivityInfo launcher = manager.getActivityInfo(activity.getComponentName(), 0);
            ActivityInfo game = manager.getActivityInfo(new ComponentName(activity, NativeGameActivity.class), 0);
            check(launcher.launchMode == ActivityInfo.LAUNCH_SINGLE_TOP, "warm package launches must reach the launcher");
            check(!game.exported, "the native game activity must be private");
        } catch (PackageManager.NameNotFoundException error) {
            throw new AssertionError("could not inspect launcher and native activity declarations", error);
        }

        File disc = new File(activity.getFilesDir(), "verified-disc-fixture");
        check(!activity.getIntent().hasExtra(CHANNEL_EXTRA), "cold launch retained the channel in its intent");
        Intent start = activity.createGameIntent(disc, false);
        check(CHANNEL.equals(start.getStringExtra(CHANNEL_EXTRA)), "cold launch did not pass the channel");
        check(start.getComponent() != null && start.getComponent().getClassName().equals(NativeGameActivity.class.getName()),
                "launch must target the private game activity");
        check(disc.getAbsolutePath().equals(start.getStringExtra("disc")), "launcher accepted the caller's disc path");
        check(start.getIntExtra(GraphicsRenderer.EXTRA_RENDERER, -1) == GraphicsRenderer.requested(activity),
                "launcher accepted the caller's renderer");
        check(LauncherLanguage.current(activity).equals(start.getStringExtra(LauncherLanguage.EXTRA_LANGUAGE)),
                "launcher accepted the caller's language");
        check(!activity.createGameIntent(disc, false).hasExtra(CHANNEL_EXTRA), "consumed channel was sent again");

        activity.onNewIntent(launcherIntent(activity));
        activity.onNewIntent(launcherIntent(activity).putExtra(CHANNEL_EXTRA, REPLACEMENT_CHANNEL));
        check(!activity.getIntent().hasExtra(CHANNEL_EXTRA), "warm launch retained the channel in its intent");
        check(REPLACEMENT_CHANNEL.equals(activity.createGameIntent(disc, false).getStringExtra(CHANNEL_EXTRA)),
                "a fresh launcher intent did not replace the pending channel");

        activity.onNewIntent(launcherIntent(activity));
        check(!activity.createGameIntent(disc, true).hasExtra(CHANNEL_EXTRA), "continuing a game sent a different channel");
        check(!activity.createGameIntent(disc, false).hasExtra(CHANNEL_EXTRA), "continuing a game left a stale channel");

        Intent bare = launcherIntent(activity).cloneFilter();
        Intent missingMarker = new Intent(bare).putExtra(CHANNEL_EXTRA, CHANNEL);
        Intent[] rejected = {
                bare, missingMarker, launcherIntent(activity).putExtra("RECOMPLAUNCHER", 1),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, 1),
                launcherIntent(activity).addFlags(Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY),
                launcherIntent(activity).setAction(Intent.ACTION_VIEW),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:0:" + TEST_KEY),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:65536:" + TEST_KEY),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:01:" + TEST_KEY),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:localhost:42:" + TEST_KEY),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:42:" + TEST_KEY + "\n"),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:42:" + TEST_KEY.substring(1)),
                launcherIntent(activity).putExtra(CHANNEL_EXTRA, "tcp:42:" + TEST_KEY.toUpperCase(Locale.ROOT))
        };
        for (Intent replacement : rejected) {
            activity.onNewIntent(launcherIntent(activity));
            activity.onNewIntent(replacement);
            check(!activity.createGameIntent(disc, false).hasExtra(CHANNEL_EXTRA),
                    "invalid launch supplied a channel or reused the previous one");
        }
    }

    private static void verifyFixture(Context context) throws IOException {
        File directory = Files.createTempDirectory(context.getCacheDir().toPath(), "achievement-test-").toFile();
        File file = new File(directory, "achievements.tsv");
        Context fixture = new ContextWrapper(context) {
            @Override public File getFilesDir() { return directory; }
        };
        try {
            AchievementCatalog catalog = AchievementCatalog.load(fixture);
            check(catalog.badges().size() == 17, "achievement catalog is incomplete");
            AchievementCatalog.Badge first = catalog.badges().get("colossus_01");
            check(first != null && first.artwork(fixture) != null, "first badge artwork is missing");
            check(catalog.progress(directory).isEmpty(), "fresh profile unexpectedly has progress");

            Files.write(file.toPath(), String.join("\n", "", "colossus_01\t1700000100", "colossus_01\t1700000000\r",
                    "colossus_02\t+1700000000", "colossus_03\t99999999999999999999", "unknown\t1700000000",
                    "campaign_complete\t1700000200").getBytes(StandardCharsets.US_ASCII));
            check(catalog.progress(directory).equals(Collections.singletonMap("colossus_01", 1700000000L)),
                    "progress counted an incomplete or invalid append or lost the first unlock date");

            String[] titles = {"O chão estremece", "The Earth Trembles", "大地が震える", "La tierra tiembla"};
            AchievementToastView toast = new AchievementToastView(fixture, catalog);
            for (int i = 0; i < LauncherLanguage.CODES.length; i++) {
                String code = LauncherLanguage.CODES[i];
                Locale locale = Locale.forLanguageTag(code);
                Map<String, AchievementCatalog.Text> translations = catalog.translations(fixture, locale);
                if ("es".equals(code) || "ja".equals(code)) {
                    check(translations.keySet().equals(catalog.badges().keySet()), "missing catalog translations in " + code);
                }
                Context labels = LauncherLanguage.localized(fixture, code);
                toast.display(first.id(), labels);
                check(toast.getVisibility() == View.VISIBLE
                                && toast.getContentDescription().toString().endsWith(titles[i]),
                        "unlock notification did not follow the selected language " + code);
            }
            Context labels = LauncherLanguage.localized(fixture, "en");
            toast.display(null, labels);
            check(toast.getVisibility() == View.GONE, "dismissed achievement notification remained visible");

            LinearLayout panel = new LinearLayout(fixture);
            AchievementPanel.populate(labels, panel);
            TextView summary = (TextView) panel.getChildAt(0);
            check(summary.getText().toString().equals("1 of 17 unlocked"), "catalog totals do not reflect saved progress");
            check(panel.getChildCount() == 18, "catalog did not render every achievement");
        } finally {
            Files.deleteIfExists(file.toPath());
            Files.delete(directory.toPath());
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
