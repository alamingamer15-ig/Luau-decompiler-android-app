package io.github.alamingamer15ig.luau_decompiler;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.text.Spannable;
import android.text.SpannableString;
import android.text.style.ForegroundColorSpan;
import android.view.Gravity;
import android.view.Window;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class MainActivity extends Activity {
    private static final int REQUEST_OPEN_FILE = 1001;
    private static final int REQUEST_SAVE_FILE = 1002;

    private static final int BACKGROUND = Color.rgb(36, 36, 36);
    private static final int SECTION = Color.rgb(48, 48, 48);
    private static final int CONTROL = Color.rgb(65, 65, 65);
    private static final int TEXT = Color.rgb(240, 240, 240);
    private static final int MUTED = Color.rgb(160, 160, 160);

    private Uri selectedFile;
    private String selectedFileName = "No file selected";
    private String decompiledOutput;

    private TextView selectedFileView;
    private TextView outputStatusView;
    private final ExecutorService decompileExecutor = Executors.newSingleThreadExecutor();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        Window window = getWindow();
        window.setStatusBarColor(Color.rgb(27, 27, 27));
        window.setNavigationBarColor(Color.rgb(27, 27, 27));
        window.getDecorView().setSystemUiVisibility(0);

        buildInterface();
    }

    private void buildInterface() {
        ScrollView scrollView = new ScrollView(this);
        scrollView.setFillViewport(true);
        scrollView.setBackgroundColor(BACKGROUND);

        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(dp(20), dp(24), dp(20), dp(24));
        scrollView.addView(page);

        TextView title = new TextView(this);
        title.setText("Luau Decompiler");
        title.setTextColor(TEXT);
        title.setTextSize(24);
        title.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        title.setPadding(dp(2), dp(4), dp(2), dp(20));
        page.addView(title);

        LinearLayout targetSection = createSection(page, "Target file");

        selectedFileView = new TextView(this);
        selectedFileView.setText(selectedFileName);
        selectedFileView.setTextColor(TEXT);
        selectedFileView.setTextSize(14);
        selectedFileView.setGravity(Gravity.CENTER_VERTICAL);
        selectedFileView.setPadding(dp(14), 0, dp(14), 0);
        selectedFileView.setBackground(rounded(CONTROL, 8));
        targetSection.addView(selectedFileView, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(52)));

        Button browseButton = createButton("Select a file");
        browseButton.setOnClickListener(v -> openFilePicker());
        LinearLayout.LayoutParams browseParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(48));
        browseParams.topMargin = dp(10);
        targetSection.addView(browseButton, browseParams);

        LinearLayout actionsSection = createSection(page, "Actions");

        Button decompileButton = createButton("Decompile file");
        decompileButton.setOnClickListener(v -> decompileSelectedFile());
        actionsSection.addView(decompileButton, buttonParams());

        Button readButton = createButton("Read decompiled output");
        readButton.setOnClickListener(v -> showOutputViewer());
        actionsSection.addView(readButton, buttonParams());

        Button writeButton = createButton("Write decompiled file");
        writeButton.setOnClickListener(v -> saveDecompiledOutput());
        actionsSection.addView(writeButton, buttonParams());

        outputStatusView = new TextView(this);
        outputStatusView.setText("No decompiled output yet.");
        outputStatusView.setTextColor(MUTED);
        outputStatusView.setTextSize(12);
        outputStatusView.setPadding(dp(4), dp(16), dp(4), 0);
        actionsSection.addView(outputStatusView);

        setContentView(scrollView);
    }

    private LinearLayout createSection(LinearLayout parent, String heading) {
        LinearLayout section = new LinearLayout(this);
        section.setOrientation(LinearLayout.VERTICAL);
        section.setPadding(dp(16), dp(16), dp(16), dp(16));
        section.setBackground(rounded(SECTION, 12));

        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
        params.bottomMargin = dp(16);
        parent.addView(section, params);

        TextView label = new TextView(this);
        label.setText(heading);
        label.setTextColor(TEXT);
        label.setTextSize(16);
        label.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        label.setPadding(0, 0, 0, dp(14));
        section.addView(label);

        return section;
    }

    private Button createButton(String text) {
        Button button = new Button(this);
        button.setText(text);
        button.setTextColor(TEXT);
        button.setTextSize(14);
        button.setAllCaps(false);
        button.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        button.setGravity(Gravity.CENTER);
        button.setMinHeight(0);
        button.setMinimumHeight(0);
        button.setPadding(dp(12), 0, dp(12), 0);
        button.setBackground(rounded(CONTROL, 8));
        return button;
    }

    private LinearLayout.LayoutParams buttonParams() {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(48));
        params.bottomMargin = dp(9);
        return params;
    }

    private GradientDrawable rounded(int color, int radiusDp) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setColor(color);
        drawable.setCornerRadius(dp(radiusDp));
        return drawable;
    }

    private int dp(float value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private void openFilePicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQUEST_OPEN_FILE);
    }

    private void decompileSelectedFile() {
        if (selectedFile == null) {
            toast("Select a bytecode file first.");
            return;
        }

        final Uri input = selectedFile;
        outputStatusView.setText("Reading bytecode and decompiling...");
        decompileExecutor.execute(() -> {
            try {
                byte[] bytecode;
                try (InputStream stream = getContentResolver().openInputStream(input);
                     ByteArrayOutputStream buffer = new ByteArrayOutputStream()) {
                    if (stream == null) {
                        throw new IllegalStateException("Unable to open selected file.");
                    }
                    byte[] chunk = new byte[8192];
                    int count;
                    while ((count = stream.read(chunk)) != -1) {
                        buffer.write(chunk, 0, count);
                    }
                    bytecode = buffer.toByteArray();
                }

                if (bytecode.length == 0) {
                    throw new IllegalArgumentException("The selected file is empty.");
                }

                String result = LuauDecompiler.decompile(bytecode);
                runOnUiThread(() -> {
                    decompiledOutput = result;
                    outputStatusView.setText("Decompilation complete · "
                            + bytecode.length + " bytes · "
                            + result.length() + " characters");
                    toast("Decompilation complete.");
                });
            } catch (Exception error) {
                showDecompilationError(error);
            } catch (LinkageError error) {
                // Includes UnsatisfiedLinkError and ExceptionInInitializerError.
                showDecompilationError(error);
            }
        });
    }

    private void showDecompilationError(Throwable error) {
        String message = error.getMessage();
        if (message == null || message.isEmpty()) {
            message = error.getClass().getSimpleName();
        }
        final String errorMessage = message;
        runOnUiThread(() -> {
            outputStatusView.setText("Decompilation failed: " + errorMessage);
            toast("Decompilation failed: " + errorMessage);
        });
    }

    private void showOutputViewer() {
        String content = decompiledOutput;
        if (content == null || content.isEmpty()) {
            content = "-- No decompiled output yet.\n"
                    + "-- Decompile a bytecode file first.";
        }

        final String output = content;
        final int pageSize = 12000;
        final int totalPages = Math.max(1, (output.length() + pageSize - 1) / pageSize);
        final int[] currentPage = {0};

        TextView codeView = new TextView(this);
        codeView.setTextSize(13);
        codeView.setTextColor(TEXT);
        codeView.setTypeface(Typeface.MONOSPACE);
        codeView.setTextIsSelectable(true);
        codeView.setPadding(dp(16), dp(16), dp(16), dp(16));
        codeView.setBackgroundColor(Color.rgb(27, 27, 27));
        codeView.setGravity(Gravity.TOP | Gravity.START);

        ScrollView codeScroll = new ScrollView(this);
        codeScroll.setFillViewport(true);
        codeScroll.addView(codeView, new ScrollView.LayoutParams(
                ScrollView.LayoutParams.MATCH_PARENT,
                ScrollView.LayoutParams.WRAP_CONTENT));

        TextView pageLabel = new TextView(this);
        pageLabel.setTextColor(MUTED);
        pageLabel.setTextSize(12);
        pageLabel.setGravity(Gravity.CENTER);

        Button previousButton = createButton("Previous");
        Button nextButton = createButton("Next");

        LinearLayout navigation = new LinearLayout(this);
        navigation.setOrientation(LinearLayout.HORIZONTAL);
        navigation.setGravity(Gravity.CENTER_VERTICAL);
        navigation.setPadding(0, dp(8), 0, 0);
        navigation.addView(previousButton, new LinearLayout.LayoutParams(
                0, dp(44), 1));
        navigation.addView(pageLabel, new LinearLayout.LayoutParams(
                0, dp(44), 1));
        navigation.addView(nextButton, new LinearLayout.LayoutParams(
                0, dp(44), 1));

        LinearLayout viewer = new LinearLayout(this);
        viewer.setOrientation(LinearLayout.VERTICAL);
        viewer.addView(codeScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(360)));
        viewer.addView(navigation);

        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle("Decompiled output")
                .setView(viewer)
                .setPositiveButton("Close", null)
                .create();

        Runnable renderPage = () -> {
            int start = currentPage[0] * pageSize;
            int finish = Math.min(output.length(), start + pageSize);
            String page = output.substring(start, finish);

            // Syntax highlighting is limited to one small page at a time.
            codeView.setText(highlightLuau(page));
            pageLabel.setText((currentPage[0] + 1) + " / " + totalPages);
            previousButton.setEnabled(currentPage[0] > 0);
            nextButton.setEnabled(currentPage[0] + 1 < totalPages);
            codeScroll.scrollTo(0, 0);
        };

        previousButton.setOnClickListener(v -> {
            if (currentPage[0] > 0) {
                currentPage[0]--;
                renderPage.run();
            }
        });
        nextButton.setOnClickListener(v -> {
            if (currentPage[0] + 1 < totalPages) {
                currentPage[0]++;
                renderPage.run();
            }
        });

        renderPage.run();
        dialog.show();
    }

    private SpannableString highlightLuau(String source) {
        SpannableString styled = new SpannableString(source);

        applyColor(styled,
                "\\b(local|function|end|if|then|else|elseif|for|while|do|repeat|until|return|break|continue|and|or|not|in|nil|true|false)\\b",
                Color.rgb(198, 120, 221));
        applyColor(styled, "\"(?:\\\\.|[^\"\\\\])*\"|'(?:\\\\.|[^'\\\\])*'",
                Color.rgb(206, 145, 120));
        applyColor(styled, "\\b\\d+(?:\\.\\d+)?\\b",
                Color.rgb(181, 206, 168));
        applyColor(styled, "--[^\\n]*",
                Color.rgb(106, 153, 85));

        return styled;
    }

    private void applyColor(SpannableString text, String expression, int color) {
        Matcher matcher = Pattern.compile(expression).matcher(text);
        while (matcher.find()) {
            text.setSpan(new ForegroundColorSpan(color), matcher.start(),
                    matcher.end(), Spannable.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
    }

    private void saveDecompiledOutput() {
        if (decompiledOutput == null || decompiledOutput.isEmpty()) {
            toast("There is no decompiled output to save yet.");
            return;
        }

        Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("text/plain");
        intent.putExtra(Intent.EXTRA_TITLE, "decompiled.lua");
        startActivityForResult(intent, REQUEST_SAVE_FILE);
    }

    private String getDisplayName(Uri uri) {
        String name = "Selected file";
        try (Cursor cursor = getContentResolver().query(
                uri, null, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                int index = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (index >= 0) {
                    name = cursor.getString(index);
                }
            }
        } catch (Exception ignored) {
        }
        return name;
    }

    private void writeOutput(Uri uri) {
        try (OutputStream stream = getContentResolver().openOutputStream(uri)) {
            if (stream == null) {
                throw new IllegalStateException("Unable to open destination");
            }
            stream.write(decompiledOutput.getBytes(StandardCharsets.UTF_8));
            toast("Decompiled output saved.");
        } catch (Exception error) {
            toast("Could not save output: " + error.getMessage());
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);

        if (resultCode != RESULT_OK || data == null || data.getData() == null) {
            return;
        }

        Uri uri = data.getData();
        if (requestCode == REQUEST_OPEN_FILE) {
            int grantedFlags = data.getFlags()
                    & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            if ((grantedFlags & Intent.FLAG_GRANT_READ_URI_PERMISSION) != 0) {
                try {
                    getContentResolver().takePersistableUriPermission(uri, grantedFlags);
                } catch (SecurityException ignored) {
                    // The provider may grant only temporary access; the current selection remains usable.
                }
            }
            selectedFile = uri;
            selectedFileName = getDisplayName(uri);
            selectedFileView.setText(selectedFileName);
            outputStatusView.setText("Target selected. Ready to decompile.");
        } else if (requestCode == REQUEST_SAVE_FILE) {
            writeOutput(uri);
        }
    }

    private void toast(String message) {
        Toast.makeText(this, message, Toast.LENGTH_SHORT).show();
    }
}
