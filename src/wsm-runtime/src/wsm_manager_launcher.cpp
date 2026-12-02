// wsml-manager — Native Wayland GTK3 + WebKitGTK (webkit2gtk-4.1) Desktop Application for WSML.
// Automatically starts wsmld in the background and hosts the WSML Manager & Setup Wizard UI
// inside a native Wayland window with file drag-and-drop support.

#include "wsm/paths.hpp"

#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace {

bool is_wsmd_listening() {
    int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    if (s < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(17421);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    bool ok = (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    ::close(s);
    return ok;
}

void ensure_wsmd_running() {
    if (is_wsmd_listening()) return;
    std::string appimage = wsm::core::env_str("APPIMAGE");
    bool use_appimage = (!appimage.empty() && ::access(appimage.c_str(), X_OK) == 0);
    std::string wsmd_path = use_appimage ? appimage : wsm::core::resolve_internal_bin("wsmld");
    if (::access(wsmd_path.c_str(), X_OK) != 0) return;

    pid_t p1 = ::fork();
    if (p1 == 0) {
        ::setsid();
        pid_t p2 = ::fork();
        if (p2 == 0) {
            int dn = ::open("/dev/null", O_RDWR);
            if (dn >= 0) {
                ::dup2(dn, STDIN_FILENO);
                ::dup2(dn, STDOUT_FILENO);
                ::dup2(dn, STDERR_FILENO);
                ::close(dn);
            }
            if (use_appimage) {
                // Give wsmld its own persistent AppImage mount independent of the GUI window's lifetime
                ::unsetenv("APPDIR");
                ::unsetenv("WSML_BUNDLE_ROOT");
                ::unsetenv("ARGV0");
                ::unsetenv("OWD");
                ::execl(wsmd_path.c_str(), wsmd_path.c_str(), "--daemon", static_cast<char*>(nullptr));
            } else {
                ::execl(wsmd_path.c_str(), wsmd_path.c_str(), static_cast<char*>(nullptr));
            }
            ::_exit(127);
        }
        ::_exit(0);
    } else if (p1 > 0) {
        int st = 0;
        ::waitpid(p1, &st, 0);
    }

    for (int i = 0; i < 50; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        if (is_wsmd_listening()) break;
    }
}

std::string js_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n' || c == '\r') continue;
        out.push_back(c);
    }
    return out;
}

void dispatch_drop_install(WebKitWebView* webview, const std::string& local_path) {
    if (!webview || local_path.empty()) return;
    std::string script = "document.body.classList.remove('dropping'); "
                         "if (window.wsmlDropInstall) window.wsmlDropInstall(\"" + js_escape(local_path) + "\");";
    webkit_web_view_evaluate_javascript(webview, script.c_str(), -1, nullptr, nullptr, nullptr, nullptr, nullptr);
}

void on_drag_data_received(GtkWidget* widget, GdkDragContext* context, gint, gint,
                           GtkSelectionData* data, guint, guint time, gpointer) {
    if (!data) return;
    gchar** uris = gtk_selection_data_get_uris(data);
    bool handled = false;
    if (uris) {
        for (int i = 0; uris[i] != nullptr; ++i) {
            if (std::strncmp(uris[i], "file://", 7) == 0) {
                gchar* path = g_filename_from_uri(uris[i], nullptr, nullptr);
                if (path) {
                    dispatch_drop_install(WEBKIT_WEB_VIEW(widget), path);
                    g_free(path);
                    handled = true;
                }
            }
        }
        g_strfreev(uris);
    }
    if (handled) {
        gtk_drag_finish(context, TRUE, FALSE, time);
        g_signal_stop_emission_by_name(widget, "drag-data-received");
    }
}

gboolean on_decide_policy(WebKitWebView* webview, WebKitPolicyDecision* decision,
                          WebKitPolicyDecisionType type, gpointer) {
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION ||
        type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        auto* nav = WEBKIT_NAVIGATION_POLICY_DECISION(decision);
        WebKitNavigationAction* act = webkit_navigation_policy_decision_get_navigation_action(nav);
        WebKitURIRequest* req = act ? webkit_navigation_action_get_request(act) : nullptr;
        const char* uri = req ? webkit_uri_request_get_uri(req) : nullptr;
        if (uri) {
            // Dropped local file fallback
            if (std::strncmp(uri, "file://", 7) == 0) {
                gchar* path = g_filename_from_uri(uri, nullptr, nullptr);
                if (path) {
                    dispatch_drop_install(webview, path);
                    g_free(path);
                }
                webkit_policy_decision_ignore(decision);
                return TRUE;
            }
            // External links (e.g. Apple SLA) open in host default browser via xdg-open
            if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION ||
                (std::strncmp(uri, "http://127.0.0.1:17421", 22) != 0 &&
                 std::strncmp(uri, "http://localhost:17421", 22) != 0)) {
                gtk_show_uri_on_window(nullptr, uri, GDK_CURRENT_TIME, nullptr);
                webkit_policy_decision_ignore(decision);
                return TRUE;
            }
        }
    }
    return FALSE;
}

gboolean on_context_menu(WebKitWebView*, WebKitContextMenu*, GdkEvent*, WebKitHitTestResult*, gpointer) {
    return wsm::core::env_str("WSML_DEVTOOLS").empty() ? TRUE : FALSE;
}

} // namespace

int main(int argc, char** argv) {
    ::signal(SIGPIPE, SIG_IGN);
    // Avoid GTK3 wl_shm + WebKitGTK NVIDIA linux-drm-syncobj-v1 ("Missing acquire timeline" Error 71) on Wayland
    ::setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);

    bool open_settings = false;
    bool open_setup = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--settings") == 0) open_settings = true;
        else if (std::strcmp(argv[i], "--setup") == 0) open_setup = true;
    }

    g_set_prgname("wsml");
    g_set_application_name("WSML");
    gtk_init(&argc, &argv);

    if (GtkSettings* st = gtk_settings_get_default()) {
        g_object_set(st, "gtk-application-prefer-dark-theme", TRUE, nullptr);
    }

    ensure_wsmd_running();

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "WSML");
    gtk_window_set_default_size(GTK_WINDOW(window), 1280, 820);

    GdkGeometry geom{};
    geom.min_width = 960;
    geom.min_height = 640;
    gtk_window_set_geometry_hints(GTK_WINDOW(window), nullptr, &geom, GDK_HINT_MIN_SIZE);

    std::string icon_png = wsm::core::resolve_ui_dir() + "/wsm.png";
    if (fs::exists(icon_png)) {
        gtk_window_set_icon_from_file(GTK_WINDOW(window), icon_png.c_str(), nullptr);
    }

    const std::string root = wsm::core::resolve_wsm_root();
    std::string data_dir = root + "/cache/webkitgtk/data";
    std::string cache_dir = root + "/cache/webkitgtk/cache";
    std::error_code ec;
    fs::create_directories(data_dir, ec);
    fs::create_directories(cache_dir, ec);

    WebKitWebsiteDataManager* mgr = webkit_website_data_manager_new(
        "base-data-directory", data_dir.c_str(),
        "base-cache-directory", cache_dir.c_str(),
        nullptr);
    WebKitWebContext* ctx = webkit_web_context_new_with_website_data_manager(mgr);
    g_object_unref(mgr);

    GtkWidget* webview = webkit_web_view_new_with_context(ctx);
    g_object_unref(ctx);

    WebKitSettings* wk_settings = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(webview));
    webkit_settings_set_enable_smooth_scrolling(wk_settings, TRUE);
    if (!wsm::core::env_str("WSML_DEVTOOLS").empty()) {
        webkit_settings_set_enable_developer_extras(wk_settings, TRUE);
    }

    GdkRGBA bg{0.075, 0.085, 0.12, 1.0};
    webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(webview), &bg);

    g_signal_connect(webview, "drag-data-received", G_CALLBACK(on_drag_data_received), nullptr);
    g_signal_connect(webview, "decide-policy", G_CALLBACK(on_decide_policy), nullptr);
    g_signal_connect(webview, "context-menu", G_CALLBACK(on_context_menu), nullptr);
    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
    // window.close() from the page (the uninstall result screen) closes the manager.
    g_signal_connect_swapped(webview, "close", G_CALLBACK(gtk_widget_destroy), window);

    gtk_container_add(GTK_CONTAINER(window), webview);

    const bool ready = fs::exists(root + "/runtime/config/runtime-ready.json");
    std::string url = (!ready || open_setup) ? "http://127.0.0.1:17421/setup" : "http://127.0.0.1:17421/";
    if (ready && !open_setup && open_settings) url += "#settings";

    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(webview), url.c_str());
    gtk_widget_show_all(window);
    gtk_main();
    return 0;
}
