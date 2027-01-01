// WebApp.java: the app around the web page (./build.sh --android-web). One activity with one WebView that shows
// build/web/, which is in the APK as assets/web/. The page does everything else: loading, drawing, touch, messages.
//
// The two talk through two things only. The app tells the page what to do in its address (?view=2&quality=low); the
// page calls the methods of Bridge below, which it finds as window.MonolithApp. The app has no permissions, so
// nothing in it reaches the network; HOST is a name that Google keeps free for files inside an app.
//
// For automatic pictures the start intent's text extra "args" holds the switches of an app made with --android,
// '|' between them: --shot <frames> --size <w> <h> --view <n|all> --variation <n|name|all> --quality <preset>
// --effect-time <s>. The pictures go into the app's own folder, files/shot.
package monolith;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.util.Base64;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.webkit.ConsoleMessage;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.TextView;
import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class WebApp extends Activity {
    private static final String TAG = "viewer", HOST = "appassets.androidplatform.net";
    private static final int OLDEST_WEBVIEW = 95;       // the first with WebAssembly's exception handling

    private WebView web;                                // null while a message is shown instead
    private boolean tour;                               // a Game Loop test: an error must end it as a crash
    private boolean shots;                              // automatic pictures: the only time the page may write files
    private volatile String insets = "0,0,0,0";         // left, top, right, bottom, in pixels (the page asks from its own thread)

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        String address = address(getIntent());
        if (address != null) open(address);
    }

    // The page's address for this start; null after a message about a switch that doesn't exist
    private String address(Intent intent) {
        Uri.Builder uri = new Uri.Builder().scheme("https").authority(HOST).path("/index.html");
        String quality = null, frames = "0", text = intent.getStringExtra("args");
        tour = "com.google.intent.action.TEST_LOOP".equals(intent.getAction());
        String[] args = tour || text == null || text.isEmpty() ? new String[0] : text.split("\\|");
        for (int i = 0; i < args.length; i++) {
            int values = args[i].equals("--size") ? 2 : 1;
            if (i + values >= args.length) return refuse(args[i] + ": a value is missing");
            switch (args[i]) {
                case "--shot": frames = args[++i]; break;       // (the last one counts, as in the native app)
                case "--size": uri.appendQueryParameter("width", args[++i]).appendQueryParameter("height", args[++i]); break;
                case "--view": uri.appendQueryParameter("view", args[++i]); break;
                case "--variation": uri.appendQueryParameter("variation", args[++i]); break;
                case "--effect-time": uri.appendQueryParameter("time", args[++i]); break;
                case "--quality": quality = args[++i]; break;
                default: return refuse(args[i] + ": this app has no such switch");
            }
        }
        shots = !frames.equals("0");
        if (shots) uri.appendQueryParameter("shot", "1").appendQueryParameter("frames", frames);
        if (tour) uri.appendQueryParameter("tour", "1");
        return uri.appendQueryParameter("quality", quality != null ? quality : startQuality()).build().toString();
    }

    private String refuse(String text) { fail(text); return null; }

    // The preset the app was built with (./build.sh --android-web --quality <preset>), from its manifest
    private String startQuality() {
        try {
            Bundle data = getPackageManager().getApplicationInfo(getPackageName(), PackageManager.GET_META_DATA).metaData;
            return data.getString("quality", "low");
        } catch (PackageManager.NameNotFoundException e) { return "low"; }
    }

    @SuppressWarnings("SetJavaScriptEnabled")
    private void open(String address) {
        PackageInfo engine = WebView.getCurrentWebViewPackage();
        String version = engine == null ? "" : engine.versionName;
        Log.i(TAG, "viewer: web view: " + (engine == null ? "none" : engine.packageName + " " + version) + ", Android " + Build.VERSION.RELEASE);
        try { web = new WebView(this); }
        catch (RuntimeException e) {        // (none installed, switched off, or being updated right now)
            Log.e(TAG, "viewer: no web view: " + e);
            fail("This app needs \"Android System WebView\", which is missing or switched off on this phone. "
                 + "Install it or switch it on in Google Play, then start the app again.");
            return;
        }
        web.setBackgroundColor(Color.BLACK);
        WebSettings settings = web.getSettings();
        // The engine's version, not the package's: another maker's web view counts its own
        Matcher chrome = Pattern.compile("Chrome/(\\d{1,6})").matcher(settings.getUserAgentString());
        int major = chrome.find() ? Integer.parseInt(chrome.group(1)) : 0;      // (0: unknown, the page checks for itself)
        if (major > 0 && major < OLDEST_WEBVIEW) {
            web.destroy();
            web = null;
            fail("This phone's web view is too old for this app (version " + major + "; it needs " + OLDEST_WEBVIEW
                 + "). Update \"Android System WebView\" (or Chrome) in Google Play, then start the app again.");
            return;
        }
        settings.setJavaScriptEnabled(true);
        settings.setUseWideViewPort(true);                      // (the page's own viewport line counts)
        settings.setMediaPlaybackRequiresUserGesture(false);
        settings.setTextZoom(100);
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setBlockNetworkLoads(true);
        web.addJavascriptInterface(new Bridge(), "MonolithApp");
        web.setWebViewClient(new Files());
        web.setWebChromeClient(new WebChromeClient() {
            // What the browser itself has to say; the page's own lines come through Bridge.log
            @Override public boolean onConsoleMessage(ConsoleMessage m) {
                log(m.messageLevel() == ConsoleMessage.MessageLevel.ERROR ? "error" : "warn", "web view: " + m.message());
                return true;
            }
        });
        web.setOnApplyWindowInsetsListener((view, in) -> {
            DisplayCutout hole = Build.VERSION.SDK_INT >= 28 ? in.getDisplayCutout() : null;
            insets = hole == null ? "0,0,0,0" : hole.getSafeInsetLeft() + "," + hole.getSafeInsetTop() + ","
                                                + hole.getSafeInsetRight() + "," + hole.getSafeInsetBottom();
            return in;
        });
        setContentView(web);
        web.requestFocus();         // (a keyboard)
        web.loadUrl(address);
    }

    // A message in place of the map, for what the page can't say itself
    private void fail(String text) {
        Log.e(TAG, "viewer: " + text);
        if (tour) throw new IllegalStateException(text);
        TextView view = new TextView(this);
        view.setText(text);
        view.setTextColor(Color.WHITE);
        view.setBackgroundColor(Color.BLACK);
        view.setTextSize(18);
        view.setGravity(Gravity.CENTER);
        int space = (int) (48 * getResources().getDisplayMetrics().density);
        view.setPadding(space, space, space, space);
        setContentView(view);
    }

    private void log(String level, String line) {
        if (level.equals("error")) {
            Log.e(TAG, line);
            if (tour) runOnUiThread(() -> { throw new IllegalStateException(line); });
        } else if (level.equals("warn")) Log.w(TAG, line);
        else Log.i(TAG, line);
    }

    // Gives the page its files, and nothing else to anyone
    private final class Files extends WebViewClient {
        @Override public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
            Uri uri = request.getUrl();
            String path = String.valueOf(uri.getPath()), type = null;
            if ("https".equals(uri.getScheme()) && HOST.equals(uri.getAuthority()) && "GET".equals(request.getMethod())) {
                switch (path) {
                    case "/index.html": type = "text/html"; break;
                    case "/index.js": type = "text/javascript"; break;
                    case "/index.wasm": type = "application/wasm"; break;
                    case "/index.data": type = "application/octet-stream"; break;
                    default: break;
                }
            }
            try {
                if (type != null) return new WebResourceResponse(type, "utf-8", getAssets().open("web" + path));
            } catch (IOException e) { Log.e(TAG, "viewer: " + path + ": " + e); }
            // (the browser's own wish for an icon is no mistake of the page)
            if (!path.equals("/favicon.ico")) log("error", "viewer: refused: " + request.getMethod() + " " + uri);
            return new WebResourceResponse("text/plain", "utf-8", 404, "Not Found", null, new ByteArrayInputStream(new byte[0]));
        }

        @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
            log("error", "viewer: refused to go to " + request.getUrl());
            return true;
        }

        // Android ended the process that draws the page (too little memory), or it crashed: without this the app would too
        @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
            web = null;
            fail(detail.didCrash() ? "The web view that draws the map stopped because of an error. Start the app again."
                                   : "Android needed the memory of this app. Close other apps, then start it again.");
            view.destroy();
            return true;
        }
    }

    // What the page may call: window.MonolithApp. Android calls these on a thread of its own
    private final class Bridge {
        @JavascriptInterface public void log(String level, String line) { WebApp.this.log(level, line); }
        @JavascriptInterface public String insets() { return insets; }
        @JavascriptInterface public void ready() { Log.i(TAG, "viewer: the first frame is on the screen"); }
        // The page shows the message itself
        @JavascriptInterface public void failed(String text) { WebApp.this.log("error", "viewer: " + text); }

        @JavascriptInterface public void picture(String name, String data) {
            File folder = getExternalFilesDir("shot");
            if (!shots || folder == null || !name.matches("[A-Za-z0-9-]+\\.png")) { WebApp.this.log("error", "viewer: refused a picture"); return; }
            try (FileOutputStream out = new FileOutputStream(new File(folder, name))) {
                out.write(Base64.decode(data, Base64.DEFAULT));
                Log.i(TAG, "viewer: shot: " + name);
            } catch (IOException e) { WebApp.this.log("error", "viewer: " + name + ": " + e); }
        }

        @JavascriptInterface public void done() {
            Log.i(TAG, tour ? "viewer: test loop: the end" : "viewer: shots done");
            if (tour) runOnUiThread(WebApp.this::finish);
        }
    }

    // #region Android's side: pause, resume, back, full screen

    @Override protected void onPause() {
        super.onPause();
        if (web != null) web.onPause();     // no frames
    }

    @Override protected void onStop() {
        super.onStop();
        if (!isFinishing()) Log.i(TAG, "viewer: in the background");
    }

    @Override protected void onResume() {
        super.onResume();
        if (web != null) web.onResume();
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        if (web != null) web.destroy();
        web = null;
    }

    // (left alone, Android 12 and later would only put the app into the background, with all its memory)
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { finish(); }

    // The bars come back with a swipe and go again by themselves (the newer way starts with Android 11)
    @SuppressWarnings("deprecation")
    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) getWindow().getDecorView().setSystemUiVisibility(
            View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }

    // #endregion
}
