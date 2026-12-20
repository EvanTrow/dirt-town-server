"use strict";
// Dirt Town server manager: the page. Talks to dtmanager.py's /api.

const $ = (id) => document.getElementById(id);

// ---- i18n (DE / EN) -----------------------------------------------------------------------------
const I18N = {
  en: {
    lang_label: "Language",
    warn_players: "Warn players for",
    btn_start: "Start",
    btn_restart: "Restart",
    btn_stop: "Stop",
    btn_kill: "Kill",
    btn_kill_title: "End the game at once, without saving",
    tab_overview: "Overview",
    tab_site: "Site",
    tab_settings: "Settings",
    tab_saves: "Saves",
    tab_mods: "Mods",
    tab_bans: "Bans",
    tab_users: "Users",
    tab_console: "Console",
    tab_logs: "Logs",
    tab_map: "3D Map",
    h_server: "Server",
    h_perf: "Performance",
    h_players: "Players",
    say_ph: "Message to players who have dtclient",
    btn_say: "Say",
    h_hosted_site: "Hosted site",
    site_note: "The server opens this site and hosts it as it starts, with no menus. Switching restarts the server: players are warned, the game saves the current site as it closes, then it opens the new one.",
    h_site: "Site",
    site_custom_label: "Or a site's .toml path",
    h_save: "Save",
    btn_host_site: "Host this site",
    h_game_settings: "Game settings",
    btn_undo: "Undo",
    btn_save_changes: "Save changes",
    h_saves: "Saves",
    saves_note: "The game writes its save every 5 minutes and as it closes, so a file it is using is replaced, removed or restored with the server stopped. With “restart” ticked, the server stops for it and starts again.",
    lbl_restart: "Restart",
    btn_upload: "Upload",
    upload_note: "An upload with the same name as a save moves that save to the backups first.",
    h_backups: "Backups",
    backups_note: "The game keeps earlier saves here, and removed or replaced saves land here too. Restore copies one back over its save.",
    h_bans: "Bans",
    ban_entry_ph: "SteamID64 or IPv4 address",
    ban_note_ph: "Note (optional)",
    btn_ban: "Ban",
    h_console: "Console",
    btn_send: "Send",
    log_server: "Server (dtserver.log)",
    log_game: "Game log",
    log_output: "Process output",
    lbl_follow: "Follow",
    btn_refresh: "Refresh",
    btn_cancel: "Cancel",
    app_title: "Dirt Town server",
    dur_d: "{d} d {h} h",
    dur_h: "{h} h {m} min",
    dur_m: "{m} min {s} s",
    dur_s: "{s} s",
    ago: "{t} ago",
    st_hosting: "Hosting",
    st_loading: "Loading the site",
    st_starting: "Starting",
    st_stopping: "Stopping",
    st_setup: "Waiting for a public IP address (Settings)",
    st_exited_re: "Exited, restarting in {t}",
    st_exited: "Exited",
    st_stopped: "Stopped",
    st_no_answer: "No answer from the manager",
    players_of_1: "{n} of 1 player",
    players_of: "{n} of {of} players",
    restart_now: "Restart now",
    start_now: "Start now",
    foot_shim: " · shim {v}, game build {b}",
    copy: "Copy",
    copied: "Copied",
    copy_fail: "Select and copy",
    server_stopping: "The server is stopping.",
    server_not_running: "The server is not running.",
    kv_state: "State",
    kv_site: "Site",
    kv_save: "Save",
    kv_host: "Host",
    kv_join: "Join",
    kv_address: "Address",
    kv_players: "Players",
    kv_up_for: "Up for",
    kv_patches: "Patches",
    kv_last_exit: "Last exit",
    kv_restarts: "Restarts",
    kv_last_task: "Last task",
    kv_console: "Console",
    kv_waiting: "Waiting",
    auto_restart: "start it again if it exits",
    site_none: "none (the game's menu)",
    save_new_desc: "start over (this start only, then its latest save)",
    save_latest: "the latest",
    players_conn_note: "{pc} connected (player_cap {cap} counts the server's own seat)",
    patch_off: "{name} (off)",
    last_exit: "status {code} {ago}{req}, after {up}",
    last_exit_req: " (asked for)",
    last_exit_fatal: ". The game said: {fatal}",
    last_task_fail: "{title} failed: {error}",
    waiting_game: "game settings for the next start: {list}",
    gpu_llvmpipe: "none: llvmpipe does the GPU work on the CPU",
    gpu_nvidia: "in use (its busy figure needs nvidia-smi in the container)",
    gpu_measuring: "measuring…",
    gpu_busy: "{pct} busy",
    gpu_whole: ", the whole GPU",
    m_cpu: "{pct} of {cpus} CPUs ({cores} cores)",
    m_vram: "Video memory",
    m_mem_label: "Memory",
    m_mem: "{gb} GB in {n} processes",
    m_ticks_label: "Ticks",
    m_ticks: "{tps} a second ({n} in the last minute)",
    m_tick_time_label: "Tick time",
    m_tick_time: "{mean} ms average, {p99} ms slow ones",
    m_frames_label: "Frames",
    m_frames: "{fps} a second",
    m_gpu_work_label: "GPU work",
    m_gpu_work: "{ms} ms a frame",
    m_gpu_work_pct: " ({pct} of the frame time)",
    m_graphics: "Graphics",
    m_sent_label: "Sent",
    m_sent: "{rate}/s to each player",
    metrics_fresh: "From the game log {log}, written {ago}. The game logs these once a minute.",
    metrics_wait: "The game logs these once a minute, the first about a minute after the site opens.",
    pcount: "{n} connected",
    th_name: "Name",
    th_address: "Address",
    th_state: "State",
    th_ping: "Ping",
    th_quality: "Quality",
    th_time: "Time",
    no_dtclient: "(no dtclient)",
    btn_kick: "Kick",
    nobody_conn: "Nobody is connected.",
    ask_kick: "Kick {who}?",
    ask_kick_label: "Reason shown to them",
    ask_kick_val: "kicked by the server",
    ask_ban: "Ban {who} and kick them?",
    ask_ban_label: "Reason",
    optional: "optional",
    ask_kill: "End the game at once? It does not save, and players drop without a warning.",
    ask_action_players: "{verb} the server? {n} player(s) are warned for {s} s.",
    action_under_way: "{verb}: under way",
    site_cur: "Now: {label}, {save}",
    site_cur_new: "starting over",
    site_cur_file: "save {file}",
    site_cur_latest: "its latest save",
    site_cur_none: "Now: no site; the game starts at its menu.",
    save_opt_latest: "Latest save",
    save_opt_latest_none: "none yet: the site starts fresh",
    save_opt_new: "Start over",
    save_opt_new_sub: "the site new, for this one start; its saves stay, and later starts continue the new one",
    from_new: "started over",
    from_file: "from {file}",
    from_latest: "from its latest save",
    ask_site_later: "Host {what}, {from}, at the server's next start?",
    ask_site_switch: "Host {what}, {from}, now?\nPlayers are warned for {s} s, the game saves the current site as it closes, and the server restarts.",
    ask_site_start: "Start the server with {what}, {from}?",
    ask_site_new_warn: "\nStarting over makes the site new for this one start; its saves stay (Saves tab), and later starts continue the new one.",
    btn_set: "Set",
    btn_switch: "Switch",
    ban_site_later: "{what} is set for the next start",
    ban_site_switch: "Switching to {what}: the server is restarting",
    ban_site_start: "Starting the server with {what}",
    tag_live: "applies at once",
    tag_restart: "on restart",
    ph_unchanged: "unchanged",
    ph_secret_set: "set; type to change",
    game_path: "The game's own settings, {path}. The game reads them as it starts, so changes wait for a restart.",
    game_path_unknown: "The game's data folder is unknown: set [server] public_ip.",
    tag_low_settings: "set by low_settings",
    low_settings_help: "Written at every start while [render] low_settings and offscreen are on.",
    player_side_sum: "Player-side settings (no effect on a server)",
    unsaved_1: "1 unsaved change",
    unsaved_n: "{n} unsaved changes",
    saved_prefix: "Saved. {parts}",
    saved_live: "Applied now: {list}.",
    saved_restart: "On restart: {list}.",
    saved_game: "Game settings saved{next}.",
    saved_game_next: " for the next start",
    btn_download: "Download",
    th_site: "Site",
    th_size: "Size",
    th_changed: "Changed",
    btn_restore: "Restore",
    btn_delete: "Delete",
    btn_remove: "Remove",
    none: "None.",
    ask_del_backup: "Delete the backup {name} for good? This cannot be undone.",
    ask_rm_save: "Move {name} to the backups?{re}",
    ask_restart_note: " The server restarts for it (players warned for {s} s).",
    ban_deleted: "Deleted {name}",
    ban_moving: "Moving {name} to the backups",
    ask_restore: "Restore {name} as {target}? The current {target} moves to the backups.{re}",
    ban_restoring: "Restoring {target}",
    err_choose_save: "Choose a .save file first",
    ban_uploaded: "Uploaded {name}{re}",
    ban_uploaded_re: "; the server restarts to put it in place",
    bans_console: "From the running server. Bans take effect at once.",
    bans_file: "From the ban file (the server is not running). Changes are read at the next start.",
    btn_unban: "Unban",
    nobody_banned: "Nobody is banned.",
    ask_unban: "Unban {entry}?",
    log_empty: "(empty)",
    h_mods: "Mods",
    mods_note: "Enable or disable server mods without deleting their files. Disabled mods are moved to mods_disabled/ next to mods/. Changes take effect after a server restart.",
    mods_restart_lbl: "Restart server after each change",
    mcount: "{active} active / {total} total",
    th_status: "Status",
    th_version: "Version",
    th_items: "Items",
    mod_active: "Active",
    mod_disabled: "Off",
    btn_enable: "Enable",
    btn_disable: "Disable",
    no_mods: "No mods installed.",
    ask_del_mod: "Delete mod {name} ({folder}) permanently? This cannot be undone.",
    ban_mod_enabled: "Enabled {name}{re}",
    ban_mod_disabled: "Disabled {name}{re}",
    ban_mod_deleted: "Deleted {name}",
    ban_mod_next: " (restart server to apply)",
    btn_enable_sel: "Enable selected",
    btn_disable_sel: "Disable selected",
    btn_delete_sel: "Delete selected",
    mods_selected: "{n} selected",
    btn_mod_upload: "Upload .zip",
    mod_upload_note: "Upload a zipped mod folder containing mod.toml (max. 256 MB). An existing active mod with the same ID is replaced.",
    err_choose_zip: "Choose a .zip file first",
    ban_mod_uploaded: "Uploaded {name}{re}",
    ask_bulk_del_mod: "Delete {n} selected mod(s) permanently? This cannot be undone.",
    ban_bulk_enabled: "{n} mod(s) enabled{re}",
    ban_bulk_disabled: "{n} mod(s) disabled{re}",
    ban_bulk_deleted: "{n} mod(s) deleted",
    h_helper_settings: "Discord Webhook & Backups",
    helper_note: "Stored in t26-helper.toml for t26-server-helper.ps1. Restart the helper/panel after saving.",
    lbl_webhook: "Discord Webhook URL",
    lbl_webhook_clear: "Clear saved webhook",
    lbl_helper_label: "Server label",
    lbl_backup_en: "Auto-backup enabled",
    lbl_backup_int: "Backup interval (min)",
    lbl_backup_keep: "Keep backups",
    btn_save_helper: "Save helper settings",
    ban_helper_saved: "Helper settings saved (restart helper to apply).",
    setup_title: "Initial setup",
    setup_note: "Create the first Admin account to unlock the server panel. Setup is only allowed locally on the server.",
    setup_remote: "For security, please open this page directly on the server (http://127.0.0.1:8080/) to create the first Admin account.",
    pass2_label: "Confirm password",
    btn_setup: "Create Admin",
    err_pass_match: "Passwords do not match.",
    btn_logout: "Logout",
    h_users: "Users",
    users_note: "Manage panel accounts stored in dtusers.json (PBKDF2-SHA256 hashed). Admins have full access; Mods can view status/logs, kick/ban and use say. For public internet access, always put HTTPS (Nginx/Caddy) in front.",
    users_note_open: "Password protection is currently OFF (no users in dtusers.json). Add the first user below — it is automatically created as Admin and enables the login screen.",
    h_user_add: "Add user",
    user_ph: "Username",
    pass_ph: "Password (min. 8 chars)",
    pass_label: "Password",
    role_admin: "Admin",
    role_mod: "Mod",
    btn_user_add: "Add",
    th_user: "User",
    th_role: "Role",
    btn_passwd: "Password",
    no_users: "No users yet (password protection is off).",
    ask_passwd: "New password for {user}:",
    ask_del_user: "Delete user {user}?",
    ban_user_added: "User {user} added",
    ban_user_added_first: "Admin {user} created. Please sign in now.",
    ban_user_passwd: "Password updated for {user}",
    ban_user_role: "Role updated for {user}",
    ban_user_deleted: "User {user} deleted",
    login_title: "Sign in",
    login_note: "Enter your Dirt Town server panel credentials.",
    btn_login: "Sign in",
    login_failed: "Invalid username or password.",
    sections: {
      server: "Server", host: "Hosted site", render: "Headless running", net: "Network",
      steam: "Steam", autohost: "Autohost (menu clicks)", autosave: "Autosave", map: "Site map",
      messages: "Auto-Messages", autorestart: "Auto-Restart", asphalt: "Asphalt (Mod)",
    },
  },
  de: {
    lang_label: "Sprache",
    warn_players: "Spieler vorwarnen",
    btn_start: "Start",
    btn_restart: "Neustart",
    btn_stop: "Stopp",
    btn_kill: "Beenden",
    btn_kill_title: "Spiel sofort beenden, ohne zu speichern",
    tab_overview: "Übersicht",
    tab_site: "Karte",
    tab_settings: "Einstellungen",
    tab_saves: "Spielstände",
    tab_mods: "Mods",
    tab_bans: "Banns",
    tab_users: "Benutzer",
    tab_console: "Konsole",
    tab_logs: "Logs",
    tab_map: "3D-Karte",
    h_server: "Server",
    h_perf: "Leistung",
    h_players: "Spieler",
    say_ph: "Nachricht an Spieler mit dtclient",
    btn_say: "Senden",
    h_hosted_site: "Gehostete Karte",
    site_note: "Der Server öffnet diese Karte beim Start direkt ohne Menüs. Ein Wechsel startet den Server neu: Spieler werden vorgewarnt, das Spiel speichert beim Beenden und lädt dann die neue Karte.",
    h_site: "Karte",
    site_custom_label: "Oder Pfad zu einer .toml-Karte",
    h_save: "Spielstand",
    btn_host_site: "Diese Karte hosten",
    h_game_settings: "Spieleinstellungen",
    btn_undo: "Verwerfen",
    btn_save_changes: "Änderungen speichern",
    h_saves: "Spielstände",
    saves_note: "Das Spiel speichert alle 5 Minuten und beim Beenden. Aktive Dateien werden daher bei gestopptem Server ersetzt, entfernt oder wiederhergestellt. Mit „Neustart“ übernimmt das Panel Stopp und Neustart.",
    lbl_restart: "Neustart",
    btn_upload: "Hochladen",
    upload_note: "Beim Hochladen mit gleichem Namen wird der vorhandene Spielstand zuerst ins Backup verschoben.",
    h_backups: "Backups",
    backups_note: "Hier liegen ältere Spielstände sowie entfernte oder ersetzte Dateien. „Wiederherstellen“ kopiert ein Backup zurück.",
    h_bans: "Banns",
    ban_entry_ph: "SteamID64 oder IPv4-Adresse",
    ban_note_ph: "Notiz (optional)",
    btn_ban: "Bannen",
    h_console: "Konsole",
    btn_send: "Senden",
    log_server: "Server (dtserver.log)",
    log_game: "Spiel-Log",
    log_output: "Prozess-Ausgabe",
    lbl_follow: "Mitlaufen",
    btn_refresh: "Aktualisieren",
    btn_cancel: "Abbrechen",
    app_title: "Dirt Town Server",
    dur_d: "{d} T {h} Std",
    dur_h: "{h} Std {m} Min",
    dur_m: "{m} Min {s} s",
    dur_s: "{s} s",
    ago: "vor {t}",
    st_hosting: "Läuft",
    st_loading: "Karte wird geladen",
    st_starting: "Startet",
    st_stopping: "Stoppt",
    st_setup: "Wartet auf öffentliche IP (Einstellungen)",
    st_exited_re: "Beendet, Neustart in {t}",
    st_exited: "Beendet",
    st_stopped: "Gestoppt",
    st_no_answer: "Keine Antwort vom Manager",
    players_of_1: "{n} von 1 Spieler",
    players_of: "{n} von {of} Spielern",
    restart_now: "Jetzt neu starten",
    start_now: "Jetzt starten",
    foot_shim: " · Shim {v}, Build {b}",
    copy: "Kopieren",
    copied: "Kopiert",
    copy_fail: "Markieren & kopieren",
    server_stopping: "Der Server wird gestoppt.",
    server_not_running: "Der Server läuft nicht.",
    kv_state: "Status",
    kv_site: "Karte",
    kv_save: "Spielstand",
    kv_host: "Host",
    kv_join: "Beitreten",
    kv_address: "Adresse",
    kv_players: "Spieler",
    kv_up_for: "Laufzeit",
    kv_patches: "Patches",
    kv_last_exit: "Letzter Stopp",
    kv_restarts: "Neustarts",
    kv_last_task: "Letzte Aufgabe",
    kv_console: "Konsole",
    kv_waiting: "Ausstehend",
    auto_restart: "bei Absturz automatisch neu starten",
    site_none: "keine (Hauptmenü)",
    save_new_desc: "neu starten (nur dieser Start, danach neuester Spielstand)",
    save_latest: "neuester",
    players_conn_note: "{pc} verbunden (player_cap {cap} zählt den Server-Slot mit)",
    patch_off: "{name} (aus)",
    last_exit: "Code {code} {ago}{req}, nach {up}",
    last_exit_req: " (angefordert)",
    last_exit_fatal: ". Meldung: {fatal}",
    last_task_fail: "{title} fehlgeschlagen: {error}",
    waiting_game: "Spieleinstellungen für den nächsten Start: {list}",
    gpu_llvmpipe: "keine: llvmpipe rechnet über die CPU",
    gpu_nvidia: "aktiv (Auslastung benötigt nvidia-smi im Container)",
    gpu_measuring: "wird gemessen…",
    gpu_busy: "{pct} ausgelastet",
    gpu_whole: ", gesamte GPU",
    m_cpu: "{pct} von {cpus} CPUs ({cores} Kerne)",
    m_vram: "Grafikspeicher",
    m_mem_label: "Arbeitsspeicher",
    m_mem: "{gb} GB in {n} Prozessen",
    m_ticks_label: "Ticks",
    m_ticks: "{tps}/s ({n} in der letzten Minute)",
    m_tick_time_label: "Tick-Zeit",
    m_tick_time: "{mean} ms Schnitt, {p99} ms Spitze",
    m_frames_label: "Frames",
    m_frames: "{fps}/s",
    m_gpu_work_label: "GPU-Zeit",
    m_gpu_work: "{ms} ms pro Frame",
    m_gpu_work_pct: " ({pct} der Frame-Zeit)",
    m_graphics: "Grafik",
    m_sent_label: "Gesendet",
    m_sent: "{rate}/s pro Spieler",
    metrics_fresh: "Aus dem Spiel-Log {log}, geschrieben {ago}. Aktualisierung einmal pro Minute.",
    metrics_wait: "Das Spiel schreibt diese Werte einmal pro Minute (erstmals ca. 1 Min nach Kartenstart).",
    pcount: "{n} verbunden",
    th_name: "Name",
    th_address: "Adresse",
    th_state: "Status",
    th_ping: "Ping",
    th_quality: "Qualität",
    th_time: "Zeit",
    no_dtclient: "(kein dtclient)",
    btn_kick: "Kicken",
    nobody_conn: "Niemand verbunden.",
    ask_kick: "{who} kicken?",
    ask_kick_label: "Grund (wird dem Spieler angezeigt)",
    ask_kick_val: "vom Server gekickt",
    ask_ban: "{who} bannen und kicken?",
    ask_ban_label: "Grund",
    optional: "optional",
    ask_kill: "Spiel sofort beenden? Es wird nicht gespeichert und Spieler fliegen ohne Warnung.",
    ask_action_players: "Aktion „{verb}“ für den Server? {n} Spieler werden {s} s vorgewarnt.",
    action_under_way: "{verb}: läuft",
    site_cur: "Aktuell: {label}, {save}",
    site_cur_new: "Neustart",
    site_cur_file: "Spielstand {file}",
    site_cur_latest: "neuester Spielstand",
    site_cur_none: "Aktuell: keine Karte (Spiel startet im Menü).",
    save_opt_latest: "Neuester Spielstand",
    save_opt_latest_none: "noch keiner vorhanden: Karte startet neu",
    save_opt_new: "Neu starten",
    save_opt_new_sub: "Karte frisch starten (nur dieser Start; alte Spielstände bleiben erhalten)",
    from_new: "neu gestartet",
    from_file: "mit {file}",
    from_latest: "mit neuestem Spielstand",
    ask_site_later: "{what} ({from}) beim nächsten Serverstart hosten?",
    ask_site_switch: "{what} ({from}) jetzt hosten?\nSpieler werden {s} s vorgewarnt, das Spiel speichert beim Beenden und startet neu.",
    ask_site_start: "Server mit {what} ({from}) starten?",
    ask_site_new_warn: "\nDie Karte startet für diesen einen Start neu; alte Spielstände bleiben unter „Spielstände“ erhalten.",
    btn_set: "Übernehmen",
    btn_switch: "Wechseln",
    ban_site_later: "{what} ist für den nächsten Start vorgemerkt",
    ban_site_switch: "Wechsel zu {what}: Server startet neu",
    ban_site_start: "Server startet mit {what}",
    tag_live: "sofort aktiv",
    tag_restart: "nach Neustart",
    ph_unchanged: "unverändert",
    ph_secret_set: "gesetzt; tippen zum Ändern",
    game_path: "Eigene Spieleinstellungen: {path}. Werden beim Start gelesen (Neustart nötig).",
    game_path_unknown: "Datenordner unbekannt: [server] public_ip setzen.",
    tag_low_settings: "durch low_settings gesetzt",
    low_settings_help: "Wird bei jedem Start überschrieben, solange [render] low_settings und offscreen aktiv sind.",
    player_side_sum: "Spielerseitige Einstellungen (ohne Wirkung auf dem Server)",
    unsaved_1: "1 ungespeicherte Änderung",
    unsaved_n: "{n} ungespeicherte Änderungen",
    saved_prefix: "Gespeichert. {parts}",
    saved_live: "Sofort aktiv: {list}.",
    saved_restart: "Nach Neustart: {list}.",
    saved_game: "Spieleinstellungen gespeichert{next}.",
    saved_game_next: " für den nächsten Start",
    btn_download: "Herunterladen",
    th_site: "Karte",
    th_size: "Größe",
    th_changed: "Geändert",
    btn_restore: "Wiederherstellen",
    btn_delete: "Löschen",
    btn_remove: "Entfernen",
    none: "Keine.",
    ask_del_backup: "Backup {name} endgültig löschen? Das kann nicht rückgängig gemacht werden.",
    ask_rm_save: "{name} in die Backups verschieben?{re}",
    ask_restart_note: " Der Server startet dafür neu (Spieler werden {s} s vorgewarnt).",
    ban_deleted: "{name} gelöscht",
    ban_moving: "{name} wird in die Backups verschoben",
    ask_restore: "{name} als {target} wiederherstellen? Die aktuelle {target} wird ins Backup verschoben.{re}",
    ban_restoring: "{target} wird wiederhergestellt",
    err_choose_save: "Bitte zuerst eine .save-Datei wählen",
    ban_uploaded: "{name} hochgeladen{re}",
    ban_uploaded_re: "; Server startet neu, um sie zu laden",
    bans_console: "Vom laufenden Server. Banns greifen sofort.",
    bans_file: "Aus der Bann-Datei (Server läuft nicht). Änderungen werden beim nächsten Start geladen.",
    btn_unban: "Entbannen",
    nobody_banned: "Niemand gebannt.",
    ask_unban: "{entry} entbannen?",
    log_empty: "(leer)",
    h_mods: "Mods",
    mods_note: "Server-Mods aktivieren oder deaktivieren, ohne Dateien zu löschen. Deaktivierte Mods landen in mods_disabled/ neben mods/. Änderungen greifen nach einem Server-Neustart.",
    mods_restart_lbl: "Server nach jeder Änderung sofort neu starten",
    mcount: "{active} aktiv / {total} gesamt",
    th_status: "Status",
    th_version: "Version",
    th_items: "Items",
    mod_active: "Aktiv",
    mod_disabled: "Aus",
    btn_enable: "Aktivieren",
    btn_disable: "Deaktivieren",
    no_mods: "Keine Mods installiert.",
    ask_del_mod: "Mod {name} ({folder}) endgültig löschen? Das kann nicht rückgängig gemacht werden.",
    ban_mod_enabled: "{name} aktiviert{re}",
    ban_mod_disabled: "{name} deaktiviert{re}",
    ban_mod_deleted: "{name} gelöscht",
    ban_mod_next: " (Neustart zum Übernehmen nötig)",
    btn_enable_sel: "Auswahl aktivieren",
    btn_disable_sel: "Auswahl deaktivieren",
    btn_delete_sel: "Auswahl löschen",
    mods_selected: "{n} ausgewählt",
    btn_mod_upload: ".zip hochladen",
    mod_upload_note: "Lade einen gezippten Mod-Ordner mit mod.toml hoch (max. 256 MB). Ein vorhandener aktiver Mod mit gleicher ID wird ersetzt.",
    err_choose_zip: "Bitte zuerst eine .zip-Datei wählen",
    ban_mod_uploaded: "{name} hochgeladen{re}",
    ask_bulk_del_mod: "{n} ausgewählte Mod(s) endgültig löschen? Das kann nicht rückgängig gemacht werden.",
    ban_bulk_enabled: "{n} Mod(s) aktiviert{re}",
    ban_bulk_disabled: "{n} Mod(s) deaktiviert{re}",
    ban_bulk_deleted: "{n} Mod(s) gelöscht",
    h_helper_settings: "Discord-Webhook & Backups",
    helper_note: "Gespeichert in t26-helper.toml für t26-server-helper.ps1. Helper/Panel nach dem Speichern neu starten.",
    lbl_webhook: "Discord-Webhook-URL",
    lbl_webhook_clear: "Gespeicherten Webhook löschen",
    lbl_helper_label: "Server-Bezeichnung",
    lbl_backup_en: "Auto-Backup aktiv",
    lbl_backup_int: "Backup-Intervall (Min)",
    lbl_backup_keep: "Backups behalten",
    btn_save_helper: "Helper-Einstellungen speichern",
    ban_helper_saved: "Helper-Einstellungen gespeichert (Helper neu starten).",
    setup_title: "Ersteinrichtung",
    setup_note: "Lege den ersten Admin-Account an, um das Serverpanel freizuschalten. Die Einrichtung ist nur lokal auf dem Server erlaubt.",
    setup_remote: "Aus Sicherheitsgründen öffne diese Seite bitte direkt auf dem Server (http://127.0.0.1:8080/), um den ersten Admin anzulegen.",
    pass2_label: "Passwort wiederholen",
    btn_setup: "Admin anlegen",
    err_pass_match: "Passwörter stimmen nicht überein.",
    btn_logout: "Abmelden",
    h_users: "Benutzer",
    users_note: "Verwalte Panel-Konten in dtusers.json (PBKDF2-SHA256-gehasht). Admins haben Vollzugriff; Mods sehen Status/Logs und dürfen kicken, bannen und say nutzen. Für öffentlichen Internet-Zugriff immer HTTPS (Nginx/Caddy) davor hängen.",
    users_note_open: "Der Passwortschutz ist aktuell AUS (noch keine Benutzer in dtusers.json). Lege unten den ersten Benutzer an – er wird automatisch Admin und aktiviert die Login-Maske.",
    h_user_add: "Benutzer anlegen",
    user_ph: "Benutzername",
    pass_ph: "Passwort (mind. 8 Zeichen)",
    pass_label: "Passwort",
    role_admin: "Admin",
    role_mod: "Mod",
    btn_user_add: "Anlegen",
    th_user: "Benutzer",
    th_role: "Rolle",
    btn_passwd: "Passwort",
    no_users: "Noch keine Benutzer (Passwortschutz ist aus).",
    ask_passwd: "Neues Passwort für {user}:",
    ask_del_user: "Benutzer {user} löschen?",
    ban_user_added: "Benutzer {user} angelegt",
    ban_user_added_first: "Admin {user} angelegt. Bitte jetzt anmelden.",
    ban_user_passwd: "Passwort für {user} geändert",
    ban_user_role: "Rolle für {user} geändert",
    ban_user_deleted: "Benutzer {user} gelöscht",
    login_title: "Anmelden",
    login_note: "Melde dich im Dirt-Town-Serverpanel an.",
    btn_login: "Anmelden",
    login_failed: "Ungültiger Benutzername oder falsches Passwort.",
    sections: {
      server: "Server", host: "Gehostete Karte", render: "Headless-Betrieb", net: "Netzwerk",
      steam: "Steam", autohost: "Autohost (Menü-Klicks)", autosave: "Autosave", map: "3D-Karte",
      messages: "Auto-Nachrichten", autorestart: "Auto-Neustart", asphalt: "Asphalt (Mod)",
    },
  },
};

let lang = (() => {
  try {
    const saved = localStorage.getItem("dt_lang");
    if (saved === "de" || saved === "en") return saved;
  } catch { /* ignore */ }
  return "en";
})();

function tr(key, vars = null) {
  const dict = I18N[lang] || I18N.en;
  let s = dict[key] !== undefined ? dict[key] : I18N.en[key];
  if (typeof s !== "string") return key;
  if (vars) for (const [k, v] of Object.entries(vars)) s = s.replaceAll(`{${k}}`, String(v));
  return s;
}

function sectionTitle(sec, fallback) {
  return (I18N[lang] && I18N[lang].sections && I18N[lang].sections[sec]) || fallback;
}

function applyLang(next, rerender = true) {
  lang = next === "de" ? "de" : "en";
  try { localStorage.setItem("dt_lang", lang); } catch { /* ignore */ }
  document.documentElement.lang = lang;
  for (const btn of document.querySelectorAll(".lang-switch button[data-lang]")) {
    btn.setAttribute("aria-pressed", btn.dataset.lang === lang ? "true" : "false");
  }
  for (const el of document.querySelectorAll("[data-i18n]")) el.textContent = tr(el.dataset.i18n);
  for (const el of document.querySelectorAll("[data-i18n-ph]")) el.placeholder = tr(el.dataset.i18nPh);
  for (const el of document.querySelectorAll("[data-i18n-title]")) el.title = tr(el.dataset.i18nTitle);
  for (const el of document.querySelectorAll("[data-i18n-aria]")) el.setAttribute("aria-label", tr(el.dataset.i18nAria));
  if (rerender && state) {
    renderHeader();
    renderOverview();
    if (tab === "settings" && changed.size + gameChanged.size > 0) updateSavebar();
    else if (loaders[tab]) loaders[tab]();
  }
}

function h(tag, props, ...kids) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (v == null || v === false) continue;
    if (k === "class") e.className = v;
    else if (k === "value") e.value = v;
    else if (k.startsWith("on")) e.addEventListener(k.slice(2), v);
    else if (k in e && typeof v !== "string") e[k] = v;
    else e.setAttribute(k, v === true ? "" : v);
  }
  for (const kid of kids.flat()) if (kid != null && kid !== false) e.append(kid instanceof Node ? kid : String(kid));
  return e;
}

async function api(path, opts = {}) {
  const post = opts.body !== undefined || opts.raw !== undefined;
  const init = { method: post ? "POST" : "GET", headers: {}, credentials: "same-origin" };
  if (post) init.headers["X-DT"] = "1";
  if (opts.raw !== undefined) {
    init.body = opts.raw;
    init.headers["Content-Type"] = "application/octet-stream";
  } else if (post) {
    init.body = JSON.stringify(opts.body);
    init.headers["Content-Type"] = "application/json";
  }
  const r = await fetch(path, init);
  let data = null;
  try { data = await r.json(); } catch { /* not JSON */ }
  if (!r.ok) throw new Error((data && data.error) || `${r.status} ${r.statusText}`);
  return data;
}

let bannerTimer = null;
function banner(msg, kind = "ok", extra = null) {
  const b = $("banner");
  b.className = `banner ${kind}`;
  b.replaceChildren(msg, extra ? " " : "", extra || "");
  clearTimeout(bannerTimer);
  if (kind === "ok" && !extra) bannerTimer = setTimeout(() => b.classList.add("hidden"), 8000);
}
const fail = (e) => banner(e.message || String(e), "bad");

// A yes/no box in the page, in place of confirm() and prompt(), which some browsers block or
// answer by themselves. Resolves to true (or the typed text, with input) for OK, null for Cancel.
let askDone = null;
function ask(message, { ok = "OK", danger = false, input = null } = {}) {
  if (askDone) askDone(null);
  const dlg = $("ask"), field = $("ask-input");
  $("ask-text").textContent = message;
  $("ask-field").classList.toggle("hidden", !input);
  if (input) {
    $("ask-label").textContent = input.label || "";
    field.type = input.type || "text";
    field.value = input.value || "";
    field.placeholder = input.placeholder || "";
  }
  $("ask-ok").textContent = ok;
  $("ask-ok").className = danger ? "danger-fill" : "primary";
  return new Promise((resolve) => {
    askDone = (v) => {
      askDone = null;
      if (dlg.open) dlg.close();
      resolve(v);
    };
    dlg.showModal();
    (input ? field : $("ask-ok")).focus();
  });
}

function askSetup() {
  const answer = (v) => askDone && askDone(v);
  $("ask-form").onsubmit = (ev) => { ev.preventDefault(); answer($("ask-field").classList.contains("hidden") ? true : $("ask-input").value); };
  $("ask-cancel").onclick = () => answer(null);
  $("ask").oncancel = (ev) => { ev.preventDefault(); answer(null); };  // Esc
  $("ask").onclick = (ev) => { if (ev.target === $("ask")) answer(null); };  // a click on the backdrop
}

function duration(s) {
  if (s == null) return "–";
  s = Math.max(0, Math.round(s));
  const d = Math.floor(s / 86400), hh = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  if (d) return tr("dur_d", { d, h: hh });
  if (hh) return tr("dur_h", { h: hh, m: String(m).padStart(2, "0") });
  if (m) return tr("dur_m", { m, s: s % 60 });
  return tr("dur_s", { s });
}
const ago = (t) => (t ? tr("ago", { t: duration(Date.now() / 1000 - t) }) : "–");
const when = (t) => new Date(t * 1000).toLocaleString();
function bytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1048576) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / 1048576).toFixed(1)} MB`;
}
const pct = (v) => `${v < 10 ? v.toFixed(1) : Math.round(v)}%`;
const warnSeconds = () => Math.max(0, Math.min(600, parseInt($("warn").value || "10", 10) || 0));

// ---- state and header ---------------------------------------------------------------------------
let state = null;

function isUp() {
  return state && ["starting", "running"].includes(state.process.state);
}

function pillFor(st) {
  const p = st.process, s = st.server;
  if (p.job) return [p.job + "…", "warn"];
  switch (p.state) {
    case "running": return [tr("st_hosting"), "ok"];
    case "starting": return [tr(s ? "st_loading" : "st_starting"), "warn"];
    case "stopping": return [tr("st_stopping"), "warn"];
    case "setup": return [tr("st_setup"), "bad"];
    case "exited":
      return [p.next_start_at ? tr("st_exited_re", { t: duration(p.next_start_at - st.now) }) : tr("st_exited"), "bad"];
    default: return [tr("st_stopped"), ""];
  }
}

function playerCount(s) {
  const n = s.players_connected, of = Math.max(0, s.cap - 1);
  return tr(of === 1 ? "players_of_1" : "players_of", { n, of });
}

function renderHeader() {
  const p = state.process, s = state.server;
  const name = (s && s.name) || state.config.name || tr("app_title");
  $("title").textContent = name;
  document.title = `${name} · ${tr("app_title")}`;
  let [text, kind] = pillFor(state);
  if (!p.job && p.state === "running" && s) text += ` · ${playerCount(s)}`;
  $("pill").textContent = text;
  $("pill").className = `pill ${kind}`;
  const busy = !!p.job;
  $("btn-start").disabled = busy || isUp() || p.state === "stopping";
  $("btn-stop").disabled = busy || !isUp();
  $("btn-restart").disabled = busy || !isUp();
  $("btn-kill").disabled = !isUp() && p.state !== "stopping";
  $("btn-kill").classList.toggle("hidden", authInfo && authInfo.role !== "admin");
  $("site-restart-label").textContent = tr(isUp() ? "restart_now" : "start_now");
  const mapLink = $("nav-map");
  if (mapLink) {
    if (state.map_url) {
      const sep = state.map_url.includes("?") ? "&" : "?";
      mapLink.href = `${state.map_url}${sep}lang=${lang}`;
      mapLink.classList.remove("hidden");
    } else if (state.map_port) {
      mapLink.href = `${location.protocol}//${location.hostname}:${state.map_port}/?lang=${lang}`;
      mapLink.classList.remove("hidden");
    } else {
      mapLink.classList.add("hidden");
    }
  }
  $("foot").textContent = `dtmanager ${state.version}` + (state.server ? tr("foot_shim", { v: state.server.version, b: state.server.build_id }) : "");
}

function kv(dl, rows) {
  dl.replaceChildren(...rows.filter(Boolean).flatMap(([k, v]) => [h("dt", {}, k), h("dd", {}, v)]));
}

function copyButton(text) {
  return h("button", {
    class: "small", type: "button",
    onclick: async (ev) => {
      try { await navigator.clipboard.writeText(text); ev.target.textContent = tr("copied"); }
      catch { ev.target.textContent = tr("copy_fail"); }
      setTimeout(() => (ev.target.textContent = tr("copy")), 1500);
    },
  }, tr("copy"));
}

const notRunning = () => tr(state.process.state === "stopping" ? "server_stopping" : "server_not_running");

function renderOverview() {
  const p = state.process, s = state.server, c = state.config, m = state.metrics || {}, u = state.usage || {};
  const join = s ? `+connect ${s.server_id}` : null;
  const lastExit = p.last_exit
    ? tr("last_exit", { code: p.last_exit.code, ago: ago(p.last_exit.at), req: p.last_exit.requested ? tr("last_exit_req") : "", up: duration(p.last_exit.uptime_s) }) +
      (p.last_exit.fatal ? tr("last_exit_fatal", { fatal: p.last_exit.fatal }) : "")
    : null;
  const auto = h("label", { class: "inline" },
    h("input", {
      type: "checkbox", checked: p.auto_restart,
      onchange: (e) => api("/api/server", { body: { action: "auto_restart", on: e.target.checked } }).then(refresh, fail),
    }), " ", tr("auto_restart"));
  kv($("status"), [
    [tr("kv_state"), pillFor(state)[0]],
    [tr("kv_site"), c.site_label || c.site || tr("site_none")],
    [tr("kv_save"), c.save === "new" ? tr("save_new_desc") : c.save || tr("save_latest")],
    s && [tr("kv_host"), s.host],
    join && [tr("kv_join"), h("span", {}, h("code", {}, join), " ", copyButton(join))],
    s && [tr("kv_address"), `${s.endpoint}`],
    s && [tr("kv_players"), tr("players_conn_note", { pc: playerCount(s), cap: s.cap })],
    p.started_at && isUp() && [tr("kv_up_for"), duration(state.now - p.started_at)],
    s && [tr("kv_patches"), h("span", {}, ...s.patches.map((x, i) =>
      h("span", { title: x.detail }, (i ? ", " : ""), x.applied ? x.name : tr("patch_off", { name: x.name }))))],
    lastExit && [tr("kv_last_exit"), lastExit],
    [tr("kv_restarts"), h("span", {}, `${p.restarts} `, auto)],
    p.last_job && !p.last_job.ok && [tr("kv_last_task"), tr("last_task_fail", { title: p.last_job.title, error: p.last_job.error })],
    // While the site loads, the game is too busy to answer the console: only an error once it hosts.
    p.state === "running" && state.console_error && [tr("kv_console"), state.console_error],
    p.pending_game_settings.length && [tr("kv_waiting"), tr("waiting_game", { list: p.pending_game_settings.join(", ") })],
  ]);

  // The game log's figures belong to this run only once it has written one since starting.
  const fresh = isUp() && m.age_s != null && p.started_at && state.now - m.age_s > p.started_at;
  const t = fresh ? m.tick : null, g = fresh ? m.gpu : null;
  const up = isUp(), gu = u.gpu;
  const engines = gu && Object.entries(gu.engines || {}).filter(([, v]) => v > 0)
    .map(([e, v]) => `${e} ${pct(v)}`).join(", ");
  const gpuText = !up ? "–"
    : !gu ? tr("gpu_llvmpipe")
    : gu.busy == null ? tr(gu.driver === "nvidia" ? "gpu_nvidia" : "gpu_measuring")
    : tr("gpu_busy", { pct: pct(gu.busy) }) + (engines && Object.keys(gu.engines).length > 1 ? ` (${engines})` : "") +
      (gu.scope === "gpu" ? tr("gpu_whole") : "");
  kv($("metrics"), [
    ["CPU", !up || u.cpu_percent == null ? "–" : tr("m_cpu", { pct: pct(u.cpu_percent), cpus: u.cpus, cores: u.cpu_cores.toFixed(2) })],
    ["GPU", up && gu && gu.name ? h("span", {}, gpuText, h("span", { class: "muted" }, ` · ${gu.name}`)) : gpuText],
    up && gu && gu.vram_mb > 0 && [tr("m_vram"), `${(gu.vram_mb / 1024).toFixed(1)} GB`],
    [tr("m_mem_label"), !up || u.rss_mb == null ? "–" : tr("m_mem", { gb: (u.rss_mb / 1024).toFixed(1), n: u.processes })],
    t && [tr("m_ticks_label"), tr("m_ticks", { tps: (t.ticks / 60).toFixed(1), n: t.ticks })],
    t && [tr("m_tick_time_label"), tr("m_tick_time", { mean: t.mean_ms.toFixed(1), p99: t.p99_ms.toFixed(1) })],
    t && [tr("m_frames_label"), tr("m_frames", { fps: t.fps.toFixed(1) })],
    g && [tr("m_gpu_work_label"), tr("m_gpu_work", { ms: g.mean_ms.toFixed(1) }) +
      (t && t.fps > 0 ? tr("m_gpu_work_pct", { pct: pct((100 * g.mean_ms * t.fps) / 1000) }) : "")],
    t && t.graphics && [tr("m_graphics"), `${t.graphics}, ${t.scale}%, ${t.px} px`],
    fresh && m.sent && [tr("m_sent_label"), tr("m_sent", { rate: bytes(m.sent.bytes_per_s) })],
  ]);
  $("metrics-note").textContent = !isUp() ? notRunning()
    : fresh ? tr("metrics_fresh", { log: m.log, ago: ago(state.now - m.age_s) })
    : tr("metrics_wait");

  const players = s ? s.players : [];
  $("pcount").textContent = s ? tr("pcount", { n: players.length }) : "";
  const head = h("tr", {}, ["#", tr("th_name"), "SteamID", tr("th_address"), tr("th_state"), tr("th_ping"), tr("th_quality"), tr("th_time"), ""].map((x, i) =>
    h("th", { class: i >= 5 && i <= 7 ? "num" : "" }, x)));
  const rows = players.map((r) => h("tr", {},
    h("td", {}, r.index), h("td", {}, r.name || h("span", { class: "muted" }, tr("no_dtclient"))),
    h("td", { class: "mono" }, r.steam_id), h("td", { class: "mono" }, r.address), h("td", {}, r.state),
    h("td", { class: "num" }, r.ping_ms >= 0 ? `${r.ping_ms} ms` : "–"),
    h("td", { class: "num" }, r.quality >= 0 ? r.quality.toFixed(2) : "–"),
    h("td", { class: "num" }, duration(r.connected_s)),
    h("td", { class: "actions" },
      h("button", { class: "small", onclick: () => kick(r) }, tr("btn_kick")),
      h("button", { class: "small danger", onclick: () => ban(r) }, tr("btn_ban")))));
  $("players").replaceChildren(h("thead", {}, head), h("tbody", {},
    rows.length ? rows : h("tr", {}, h("td", { class: "empty", colSpan: 9 }, isUp() ? tr("nobody_conn") : notRunning()))));
}

async function command(line) {
  const r = await api("/api/console", { body: { line } });
  return r.reply;
}

async function kick(r) {
  const reason = await ask(tr("ask_kick", { who: r.name || r.steam_id }),
    { ok: tr("btn_kick"), danger: true, input: { label: tr("ask_kick_label"), value: tr("ask_kick_val") } });
  if (reason === null) return;
  try { banner(await command(`kick ${r.conn} ${reason}`)); refresh(); } catch (e) { fail(e); }
}

async function ban(r) {
  const reason = await ask(tr("ask_ban", { who: r.name || r.steam_id }),
    { ok: tr("btn_ban"), danger: true, input: { label: tr("ask_ban_label"), placeholder: tr("optional") } });
  if (reason === null) return;
  try { banner(await command(`ban ${r.index} ${reason}`)); refresh(); } catch (e) { fail(e); }
}

let lastJob = null;
async function refresh() {
  try {
    state = await api("/api/state");
    renderHeader();
    renderOverview();
    // A finished task (a site switch, a save put in place) changes what the Site and Saves tabs show.
    const job = state.process.job;
    if (lastJob && !job && (tab === "site" || tab === "saves" || tab === "mods")) loaders[tab]();
    lastJob = job;
  } catch (e) {
    $("pill").textContent = tr("st_no_answer");
    $("pill").className = "pill bad";
  }
}

async function serverAction(action) {
  const seconds = warnSeconds();
  const verbs = { stop: tr("btn_stop"), restart: tr("btn_restart"), kill: tr("btn_kill") };
  if (action === "kill" &&
      !await ask(tr("ask_kill"), { ok: tr("btn_kill"), danger: true })) return;
  if ((action === "stop" || action === "restart") && state && state.server && state.server.players_connected &&
      !await ask(tr("ask_action_players", { verb: verbs[action], n: state.server.players_connected, s: seconds }),
        { ok: verbs[action] })) return;
  try {
    await api("/api/server", { body: { action, seconds } });
    banner(tr("action_under_way", { verb: verbs[action] || tr("btn_start") }));
    refresh();
  } catch (e) { fail(e); }
}

// ---- site ---------------------------------------------------------------------------------------
let levels = null;

async function loadSite() {
  try { levels = await api("/api/levels"); } catch (e) { return fail(e); }
  const cur = levels.site;
  const known = levels.sites.some((s) => s.id === cur);
  $("site-current").textContent = cur
    ? tr("site_cur", {
        label: (levels.sites.find((s) => s.id === cur) || { label: cur }).label,
        save: levels.save === "new" ? tr("site_cur_new") : levels.save ? tr("site_cur_file", { file: levels.save }) : tr("site_cur_latest"),
      })
    : tr("site_cur_none");
  $("site-custom").value = known ? "" : cur;
  // Another site starts from its latest save: a save choice (above all "start over") never
  // carries over from one site to the next.
  $("site-list").replaceChildren(...levels.sites.map((s) => h("label", { class: "choice" },
    h("input", { type: "radio", name: "site", value: s.id, checked: s.id === cur, onchange: () => { $("site-custom").value = ""; renderSaves(""); } }),
    h("span", {}, s.label, h("small", {}, s.kind)))));
  renderSaves(levels.save);
}

function chosenSite() {
  const custom = $("site-custom").value.trim();
  if (custom) return custom;
  const r = document.querySelector("input[name=site]:checked");
  return r ? r.value : "";
}

function renderSaves(selected) {
  const site = chosenSite();
  const stem = site.replace(/^.*[\\/]/, "").replace(/\.toml$/, "");
  const files = levels.saves.filter((s) => s.site === stem);
  const sel = selected !== undefined ? selected : (document.querySelector("input[name=save]:checked") || {}).value || "";
  const opt = (value, title, sub) => h("label", { class: "choice" },
    h("input", { type: "radio", name: "save", value, checked: value === sel || (value === "" && sel === "latest") }),
    h("span", {}, title, h("small", {}, sub)));
  $("save-list").replaceChildren(
    opt("", tr("save_opt_latest"), files.length ? `${files[0].name}, ${ago(files[0].mtime)}` : tr("save_opt_latest_none")),
    opt("new", tr("save_opt_new"), tr("save_opt_new_sub")),
    ...files.map((f) => opt(f.name, f.name, `${bytes(f.size)}, ${when(f.mtime)}`)));
}

async function applySite() {
  const site = chosenSite();
  const save = (document.querySelector("input[name=save]:checked") || {}).value || "";
  const restart = $("site-restart").checked;
  const seconds = warnSeconds();
  const up = isUp();
  const what = site ? (levels.sites.find((s) => s.id === site) || { label: site }).label : tr("site_none");
  const from = save === "new" ? tr("from_new") : save ? tr("from_file", { file: save }) : tr("from_latest");
  let msg = !restart ? tr("ask_site_later", { what, from })
    : up ? tr("ask_site_switch", { what, from, s: seconds })
    : tr("ask_site_start", { what, from });
  if (save === "new") msg += tr("ask_site_new_warn");
  if (!await ask(msg, { ok: !restart ? tr("btn_set") : up ? tr("btn_switch") : tr("btn_start"), danger: save === "new" })) return;
  try {
    await api("/api/level", { body: { site, save, restart, seconds } });
    banner(!restart ? tr("ban_site_later", { what }) : up ? tr("ban_site_switch", { what }) : tr("ban_site_start", { what }));
    setTimeout(loadSite, 1000);
    refresh();
  } catch (e) { fail(e); }
}

// ---- settings -----------------------------------------------------------------------------------
let settings = null;
const changed = new Map(); // id -> value
const gameChanged = new Map();
let activeSettingsGroup = localStorage.getItem("dt_settings_tab") || "server";
let autoSaveTimer = null;

const SETTINGS_GROUPS = [
  { id: "server",      en: "Server",           de: "Server",           secs: ["server", "host", "steam"] },
  { id: "perf",        en: "Render & Network", de: "Render & Netz",    secs: ["render", "net"] },
  { id: "messages",    en: "Auto-Messages",    de: "Auto-Nachrichten", secs: ["messages"] },
  { id: "autorestart", en: "Auto-Restart",     de: "Auto-Neustart",    secs: ["autorestart"] },
  { id: "map",         en: "Map & Advanced",   de: "Karte & Extras",   secs: ["map", "asphalt", "autohost", "autosave"] },
  { id: "game",        en: "Game",             de: "Spiel",            secs: [] },
  { id: "helper",      en: "Discord & Backup", de: "Discord & Backup", secs: [] },
];

function isAutoSaveOn() {
  return localStorage.getItem("dt_settings_autosave") === "1";
}

let autoSaveToastTimer = null;

function setAutoSaveState(msg, autoHideMs = 0) {
  const el = $("autosave-toast");
  if (!el) return;
  clearTimeout(autoSaveToastTimer);
  if (!msg) {
    el.classList.remove("show");
    return;
  }
  el.textContent = msg;
  el.classList.toggle("err", msg.includes("Fehler") || msg.includes("Error"));
  el.classList.add("show");
  if (autoHideMs > 0) {
    autoSaveToastTimer = setTimeout(() => el.classList.remove("show"), autoHideMs);
  }
}

function applySettingsSubtab(groupId) {
  activeSettingsGroup = groupId;
  localStorage.setItem("dt_settings_tab", groupId);
  const g = SETTINGS_GROUPS.find((x) => x.id === groupId) || SETTINGS_GROUPS[0];
  document.querySelectorAll("#settings-subtabs .subtab").forEach((b) => {
    b.classList.toggle("active", b.dataset.group === g.id);
    b.setAttribute("aria-selected", b.dataset.group === g.id ? "true" : "false");
  });
  document.querySelectorAll("#settings-form .card").forEach((c) => {
    c.classList.toggle("hidden", !g.secs.includes(c.dataset.section));
  });
  const gameCard = $("settings-card-game");
  if (gameCard) gameCard.classList.toggle("hidden", g.id !== "game");
  const helperCard = $("settings-card-helper");
  if (helperCard) helperCard.classList.toggle("hidden", g.id !== "helper");
}

function renderSettingsSubtabs() {
  const bar = $("settings-subtabs");
  if (!bar) return;
  bar.replaceChildren(...SETTINGS_GROUPS.map((g) => {
    const dirty = g.id === "game"
      ? gameChanged.size > 0
      : g.secs.some((s) => [...changed.keys()].some((k) => k.startsWith(s + ".")));
    return h("button", {
      type: "button",
      class: "subtab" + (g.id === activeSettingsGroup ? " active" : "") + (dirty ? " dirty" : ""),
      role: "tab",
      "data-group": g.id,
      onclick: () => applySettingsSubtab(g.id),
    }, lang === "de" ? g.de : g.en, dirty ? h("span", { class: "dot" }, " ●") : "");
  }));
  const as = $("settings-autosave");
  if (as) {
    as.checked = isAutoSaveOn();
    as.onchange = () => {
      localStorage.setItem("dt_settings_autosave", as.checked ? "1" : "0");
      setAutoSaveState("");
      if (as.checked && (changed.size || gameChanged.size)) scheduleAutoSave();
      updateSavebar();
    };
  }
}

function scheduleAutoSave() {
  if (!isAutoSaveOn()) return;
  clearTimeout(autoSaveTimer);
  setAutoSaveState(lang === "de" ? "Speichert..." : "Saving...");
  autoSaveTimer = setTimeout(() => {
    if (changed.size || gameChanged.size) saveSettings(true);
  }, 1200);
}

function parseMsgEntry(raw) {
  const m = String(raw || "").match(/^(\d{1,4})\|\s*(.*)$/);
  if (m && parseInt(m[1], 10) > 0) return { mins: String(parseInt(m[1], 10)), text: m[2] };
  return { mins: "", text: String(raw || "") };
}

function messageListEditor(value, onchange) {
  const items = (value || []).map(parseMsgEntry);
  const box = h("div", { class: "msg-list" });
  const rowsWrap = h("div", { class: "msg-rows" });

  function emit() {
    const out = [];
    for (const it of items) {
      const t = it.text.trim();
      if (!t) continue;
      const mins = parseInt(it.mins, 10);
      out.push(mins > 0 ? `${Math.min(1440, mins)}|${t}` : t);
    }
    onchange(out);
  }

  function render() {
    rowsWrap.replaceChildren(...items.map((it, idx) => {
      const txt = h("input", {
        type: "text", class: "msg-text", value: it.text,
        placeholder: lang === "de" ? "Nachrichtentext..." : "Message text...",
        oninput: (e) => { it.text = e.target.value; emit(); },
      });
      const mins = h("input", {
        type: "number", class: "msg-mins", value: it.mins, min: 1, max: 1440,
        placeholder: lang === "de" ? "Std." : "Def.",
        title: lang === "de" ? "Eigene Minuten (leer = Standard-Intervall)" : "Custom minutes (empty = default interval)",
        oninput: (e) => { it.mins = e.target.value; emit(); },
      });
      const del = h("button", {
        type: "button", class: "msg-del", title: lang === "de" ? "Entfernen" : "Remove",
        onclick: () => { items.splice(idx, 1); render(); emit(); },
      }, "×");
      return h("div", { class: "msg-row" }, txt, mins, h("span", { class: "msg-unit" }, "min"), del);
    }));
  }

  const addBtn = h("button", {
    type: "button", class: "msg-add",
    onclick: () => { items.push({ mins: "", text: "" }); render(); },
  }, lang === "de" ? "+ Nachricht hinzufügen" : "+ Add message");

  render();
  box.append(rowsWrap, addBtn);
  return box;
}

function fieldInput(kind, value, onchange, opts = {}) {
  if (opts.id === "messages.list") {
    return messageListEditor(value, onchange);
  }
  if (kind === "bool") {
    return h("input", { type: "checkbox", checked: !!value, disabled: opts.disabled, onchange: (e) => onchange(e.target.checked) });
  }
  if (kind === "list") {
    return h("textarea", { value: (value || []).join("\n"), oninput: (e) => onchange(e.target.value.split("\n").map((x) => x.trim()).filter(Boolean)) });
  }
  if (kind === "int" || kind === "float") {
    return h("input", {
      type: "number", value: String(value), step: kind === "float" ? "any" : "1", disabled: opts.disabled,
      min: opts.min ?? undefined, max: opts.max ?? undefined,
      oninput: (e) => e.target.value !== "" && onchange(kind === "int" ? parseInt(e.target.value, 10) : parseFloat(e.target.value)),
    });
  }
  return h("input", {
    type: kind === "secret" ? "password" : "text", value: value ?? "", disabled: opts.disabled,
    placeholder: kind === "secret" ? tr("ph_unchanged") : "", autocomplete: kind === "secret" ? "new-password" : "off",
    oninput: (e) => onchange(e.target.value),
  });
}

function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }

async function loadSettings() {
  try { settings = await api("/api/settings"); } catch (e) { return fail(e); }
  changed.clear();
  gameChanged.clear();
  const bySection = {};
  for (const k of settings.schema) (bySection[k.section] ||= []).push(k);
  const cards = Object.entries(settings.sections).map(([sec, title]) => {
    const rows = (bySection[sec] || []).flatMap((k) => {
      const orig = settings.values[k.id];
      const wrap = h("div", { class: "field" });
      const label = h("div", { class: "label" }, k.label,
        h("span", { class: k.live ? "tag live" : "tag" }, tr(k.live ? "tag_live" : "tag_restart")),
        h("small", {}, `${k.section}.${k.key}`));
      const input = fieldInput(k.kind, k.kind === "secret" ? "" : orig, (v) => {
        if (k.kind === "secret" ? v === "" : same(v, orig)) changed.delete(k.id); else changed.set(k.id, v);
        label.style.color = changed.has(k.id) ? "var(--accent)" : "";
        updateSavebar();
      }, { min: k.min, max: k.max, id: k.id });
      if (k.kind === "secret" && orig) input.placeholder = tr("ph_secret_set");
      wrap.append(input, k.help ? h("div", { class: "help" }, k.help) : "");
      return [label, wrap];
    });
    return h("div", { class: "card", "data-section": sec }, h("h2", {}, sectionTitle(sec, title)), h("div", { class: "fields" }, rows));
  });
  $("settings-form").replaceChildren(...cards);

  const g = settings.game;
  $("game-path").textContent = g.path
    ? tr("game_path", { path: g.path })
    : tr("game_path_unknown");
  const gameRow = (s) => {
    const label = h("div", { class: "label" }, s.key, s.managed ? h("span", { class: "tag" }, tr("tag_low_settings")) : "");
    const field = h("div", { class: "field" }, fieldInput(s.kind, s.value, (v) => {
      if (same(v, s.value)) gameChanged.delete(s.key); else gameChanged.set(s.key, v);
      label.style.color = gameChanged.has(s.key) ? "var(--accent)" : "";
      updateSavebar();
    }, { disabled: s.managed }),
    s.help ? h("div", { class: "help" }, s.help) : "",
    s.managed ? h("div", { class: "help" }, tr("low_settings_help")) : "");
    return [label, field];
  };
  const main = g.values.filter((s) => !s.player_side), player = g.values.filter((s) => s.player_side);
  $("game-form").replaceChildren(
    h("div", { class: "fields" }, main.flatMap(gameRow)),
    player.length ? h("details", {}, h("summary", {}, tr("player_side_sum")),
      h("div", { class: "fields" }, player.flatMap(gameRow))) : "");
  updateSavebar();
  renderSettingsSubtabs();
  applySettingsSubtab(activeSettingsGroup);
  loadHelperSettings();
}

async function loadHelperSettings() {
  try {
    const r = await api("/api/helper-settings");
    const v = r.values || {};
    $("helper-webhook").value = "";
    $("helper-webhook").placeholder = r.webhook_set ? tr("ph_secret_set") : "https://discord.com/api/webhooks/...";
    $("helper-webhook-clear").checked = false;
    $("helper-label").value = v.server_label ?? "";
    $("helper-backup-en").checked = !!v.backup_enabled;
    $("helper-backup-int").value = String(v.backup_interval_min ?? 30);
    $("helper-backup-keep").value = String(v.backup_keep ?? 24);
  } catch { /* ignore */ }
}

async function saveHelperSettings(ev) {
  ev.preventDefault();
  try {
    await api("/api/helper-settings", {
      body: {
        discord_webhook_url: $("helper-webhook").value.trim(),
        clear_webhook: $("helper-webhook-clear").checked,
        server_label: $("helper-label").value.trim(),
        backup_enabled: $("helper-backup-en").checked,
        backup_interval_min: parseInt($("helper-backup-int").value || "30", 10),
        backup_keep: parseInt($("helper-backup-keep").value || "24", 10),
      },
    });
    banner(tr("ban_helper_saved"));
    loadHelperSettings();
  } catch (e) { fail(e); }
}

function updateSavebar() {
  const n = changed.size + gameChanged.size;
  $("savebar").classList.toggle("hidden", n === 0 || isAutoSaveOn());
  $("savebar-text").textContent = n === 1 ? tr("unsaved_1") : tr("unsaved_n", { n });
  renderSettingsSubtabs();
  if (n > 0 && isAutoSaveOn()) scheduleAutoSave();
}

async function saveSettings(isAuto = false) {
  clearTimeout(autoSaveTimer);
  try {
    const parts = [];
    let restartNeeded = false;
    if (changed.size) {
      const r = await api("/api/settings", { body: { values: Object.fromEntries(changed) } });
      if (r.live.length) parts.push(tr("saved_live", { list: r.live.map((x) => `${x.id} (${x.reply})`).join("; ") }));
      if (r.restart.length) { parts.push(tr("saved_restart", { list: r.restart.join(", ") })); restartNeeded = true; }
      if (isAuto && settings) {
        for (const [k, v] of changed.entries()) settings.values[k] = v;
        changed.clear();
      }
    }
    if (gameChanged.size) {
      const r = await api("/api/game-settings", { body: { values: Object.fromEntries(gameChanged) } });
      parts.push(tr("saved_game", { next: r.restart ? tr("saved_game_next") : "" }));
      restartNeeded ||= r.restart;
      if (isAuto && settings && settings.game) {
        for (const s of settings.game.values) {
          if (gameChanged.has(s.key)) s.value = gameChanged.get(s.key);
        }
        gameChanged.clear();
      }
    }
    if (isAuto) {
      updateSavebar();
      setAutoSaveState(lang === "de"
        ? (restartNeeded ? "Gespeichert ✓ (Neustart nötig)" : "Gespeichert ✓")
        : (restartNeeded ? "Saved ✓ (restart needed)" : "Saved ✓"), 4000);
      refresh();
      return;
    }
    const btn = restartNeeded && isUp() ? h("button", { class: "small", onclick: () => serverAction("restart") }, tr("restart_now")) : null;
    banner(tr("saved_prefix", { parts: parts.join(" ") }), "ok", btn);
    loadSettings();
    refresh();
  } catch (e) {
    if (isAuto) setAutoSaveState(lang === "de" ? "Fehler!" : "Error!");
    fail(e);
  }
}

// ---- saves --------------------------------------------------------------------------------------
async function loadSaves() {
  let r;
  try { r = await api("/api/saves"); } catch (e) { return fail(e); }
  const link = (kind, name) => h("a", { href: `/api/saves/file?kind=${kind}&name=${encodeURIComponent(name)}`, download: name }, tr("btn_download"));
  const table = (el, rows, kind) => {
    const head = h("tr", {}, [tr("th_name"), tr("th_site"), tr("th_size"), tr("th_changed"), ""].map((x, i) => h("th", { class: i === 2 ? "num" : "" }, x)));
    const body = rows.map((f) => h("tr", {},
      h("td", { class: "mono" }, f.name), h("td", {}, f.site), h("td", { class: "num" }, bytes(f.size)),
      h("td", { title: when(f.mtime) }, ago(f.mtime)),
      h("td", { class: "actions" }, link(kind, f.name), " ",
        kind === "backup" ? h("button", { class: "small", onclick: () => restore(f.name) }, tr("btn_restore")) : "",
        h("button", { class: "small danger", onclick: () => removeSave(kind, f.name) }, tr(kind === "backup" ? "btn_delete" : "btn_remove")))));
    el.replaceChildren(h("thead", {}, head), h("tbody", {}, body.length ? body : h("tr", {}, h("td", { class: "empty", colSpan: 5 }, tr("none")))));
  };
  table($("saves"), r.saves, "saves");
  table($("backups"), r.backups, "backup");
}

async function removeSave(kind, name) {
  const re = isUp() ? tr("ask_restart_note", { s: warnSeconds() }) : "";
  const msg = kind === "backup"
    ? tr("ask_del_backup", { name })
    : tr("ask_rm_save", { name, re });
  if (!await ask(msg, { ok: tr(kind === "backup" ? "btn_delete" : "btn_remove"), danger: true })) return;
  try {
    await api("/api/saves/remove", { body: { kind, name, restart: kind === "saves" && isUp(), seconds: warnSeconds() } });
    banner(tr(kind === "backup" ? "ban_deleted" : "ban_moving", { name }));
    setTimeout(loadSaves, 800);
  } catch (e) { fail(e); }
}

async function restore(name) {
  const target = name.replace(/-\d{8}-\d{6}(?:-\d+)?(?=\.save$)/, "");
  const re = isUp() ? tr("ask_restart_note", { s: warnSeconds() }) : "";
  if (!await ask(tr("ask_restore", { name, target, re }), { ok: tr("btn_restore") })) return;
  try {
    await api("/api/saves/restore", { body: { name, restart: isUp(), seconds: warnSeconds() } });
    banner(tr("ban_restoring", { target }));
    setTimeout(loadSaves, 800);
    refresh();
  } catch (e) { fail(e); }
}

async function upload(ev) {
  ev.preventDefault();
  const file = $("upload-file").files[0];
  if (!file) return banner(tr("err_choose_save"), "bad");
  const restart = $("upload-restart").checked && isUp();
  try {
    await api(`/api/saves/upload?name=${encodeURIComponent(file.name)}&restart=${restart ? 1 : 0}&seconds=${warnSeconds()}`, { raw: file });
    banner(tr("ban_uploaded", { name: file.name, re: restart ? tr("ban_uploaded_re") : "" }));
    $("upload-file").value = "";
    setTimeout(loadSaves, 800);
  } catch (e) { fail(e); }
}

// ---- mods ---------------------------------------------------------------------------------------
const selectedMods = new Set();

function updateModBulkBar() {
  const n = selectedMods.size;
  $("mods-bulk").classList.toggle("hidden", n === 0);
  $("mods-sel-count").textContent = tr("mods_selected", { n });
}

async function loadMods() {
  let r;
  try { r = await api("/api/mods"); } catch (e) { return fail(e); }
  selectedMods.clear();
  $("mods-path").textContent = r.path || "";
  const active = r.mods.filter((m) => m.enabled).length;
  $("mcount").textContent = tr("mcount", { active, total: r.mods.length });
  const allCb = h("input", {
    type: "checkbox",
    onchange: (e) => {
      selectedMods.clear();
      for (const cb of document.querySelectorAll("#mods tbody input.mod-cb")) {
        cb.checked = e.target.checked;
        if (cb.checked) selectedMods.add(cb.dataset.folder);
      }
      updateModBulkBar();
    },
  });
  const head = h("tr", {},
    h("th", {}, allCb),
    ...[tr("th_status"), tr("th_name"), tr("th_version"), tr("th_items"), tr("th_size"), ""].map((x, i) =>
      h("th", { class: i >= 3 && i <= 4 ? "num" : "" }, x)));
  const rows = r.mods.map((m) => h("tr", { class: m.enabled ? "" : "muted" },
    h("td", {}, h("input", {
      type: "checkbox", class: "mod-cb", "data-folder": m.folder,
      onchange: (e) => {
        if (e.target.checked) selectedMods.add(m.folder); else selectedMods.delete(m.folder);
        allCb.checked = selectedMods.size === r.mods.length && r.mods.length > 0;
        updateModBulkBar();
      },
    })),
    h("td", {}, h("span", { class: m.enabled ? "tag live" : "tag" }, tr(m.enabled ? "mod_active" : "mod_disabled"))),
    h("td", {}, h("strong", {}, m.name),
      h("div", { class: "muted mono mod-sub" },
        m.folder + (m.id !== m.folder ? ` · ${m.id}` : "") + (m.author ? ` · ${m.author}` : "") + (m.workshop ? " · Workshop" : ""))),
    h("td", { class: "mono" }, m.version || "–"),
    h("td", { class: "num" }, m.items || "0"),
    h("td", { class: "num" }, bytes(m.size)),
    h("td", { class: "actions" },
      h("button", { class: "small", onclick: () => toggleMod(m) }, tr(m.enabled ? "btn_disable" : "btn_enable")),
      h("button", { class: "small danger", onclick: () => deleteMod(m) }, tr("btn_delete")))));
  $("mods").replaceChildren(h("thead", {}, head), h("tbody", {},
    rows.length ? rows : h("tr", {}, h("td", { class: "empty", colSpan: 7 }, tr("no_mods")))));
  updateModBulkBar();
}

async function toggleMod(m) {
  const enable = !m.enabled;
  const restart = $("mods-restart").checked;
  try {
    await api("/api/mods", { body: { action: "toggle", folder: m.folder, enabled: enable, restart, seconds: warnSeconds() } });
    const re = restart && isUp() ? "" : tr("ban_mod_next");
    const btn = !restart && isUp() ? h("button", { class: "small", onclick: () => serverAction("restart") }, tr("restart_now")) : null;
    banner(tr(enable ? "ban_mod_enabled" : "ban_mod_disabled", { name: m.name, re }), "ok", btn);
    setTimeout(loadMods, restart && isUp() ? 800 : 150);
    if (restart) refresh();
  } catch (e) { fail(e); }
}

async function deleteMod(m) {
  if (!await ask(tr("ask_del_mod", { name: m.name, folder: m.folder }), { ok: tr("btn_delete"), danger: true })) return;
  const restart = $("mods-restart").checked;
  try {
    await api("/api/mods", { body: { action: "delete", folder: m.folder, restart, seconds: warnSeconds() } });
    banner(tr("ban_mod_deleted", { name: m.name }));
    setTimeout(loadMods, 500);
    if (restart) refresh();
  } catch (e) { fail(e); }
}

async function bulkToggleMods(enable) {
  const folders = Array.from(selectedMods);
  if (!folders.length) return;
  const restart = $("mods-restart").checked;
  try {
    await api("/api/mods", { body: { action: "bulk_toggle", folders, enabled: enable, restart, seconds: warnSeconds() } });
    const re = restart && isUp() ? "" : tr("ban_mod_next");
    const btn = !restart && isUp() ? h("button", { class: "small", onclick: () => serverAction("restart") }, tr("restart_now")) : null;
    banner(tr(enable ? "ban_bulk_enabled" : "ban_bulk_disabled", { n: folders.length, re }), "ok", btn);
    setTimeout(loadMods, restart && isUp() ? 800 : 150);
    if (restart) refresh();
  } catch (e) { fail(e); }
}

async function bulkDeleteMods() {
  const folders = Array.from(selectedMods);
  if (!folders.length) return;
  if (!await ask(tr("ask_bulk_del_mod", { n: folders.length }), { ok: tr("btn_delete"), danger: true })) return;
  const restart = $("mods-restart").checked;
  try {
    await api("/api/mods", { body: { action: "bulk_delete", folders, restart, seconds: warnSeconds() } });
    banner(tr("ban_bulk_deleted", { n: folders.length }));
    setTimeout(loadMods, 500);
    if (restart) refresh();
  } catch (e) { fail(e); }
}

async function uploadMod(ev) {
  ev.preventDefault();
  const file = $("mod-upload-file").files[0];
  if (!file) return banner(tr("err_choose_zip"), "bad");
  const restart = $("mods-restart").checked && isUp();
  try {
    const r = await api(`/api/mods/upload?name=${encodeURIComponent(file.name)}&restart=${restart ? 1 : 0}&seconds=${warnSeconds()}`, { raw: file });
    const re = restart ? "" : tr("ban_mod_next");
    const btn = !restart && isUp() ? h("button", { class: "small", onclick: () => serverAction("restart") }, tr("restart_now")) : null;
    banner(tr("ban_mod_uploaded", { name: r.name || file.name, re }), "ok", btn);
    $("mod-upload-file").value = "";
    setTimeout(loadMods, restart ? 800 : 200);
    if (restart) refresh();
  } catch (e) { fail(e); }
}

// ---- auth & users -------------------------------------------------------------------------------
let authInfo = { auth_required: false, needs_setup: false, is_local: false, has_users: false, user: null, role: null };

function applyAuthUi() {
  const needsSetup = !!authInfo.needs_setup;
  const locked = needsSetup || (authInfo.auth_required && authInfo.has_users && !authInfo.user);
  $("setup-screen").classList.toggle("hidden", !needsSetup);
  if (needsSetup) {
    $("setup-remote").classList.toggle("hidden", !!authInfo.is_local);
    $("setup-fields").classList.toggle("hidden", !authInfo.is_local);
  }
  $("login-screen").classList.toggle("hidden", needsSetup || !locked);
  const badge = $("user-badge");
  const logoutBtn = $("btn-logout");
  if (authInfo.user && authInfo.has_users) {
    badge.textContent = `${authInfo.user} · ${tr(authInfo.role === "admin" ? "role_admin" : "role_mod")}`;
    badge.classList.remove("hidden");
    logoutBtn.classList.remove("hidden");
  } else {
    badge.classList.add("hidden");
    logoutBtn.classList.add("hidden");
  }
  const isAdmin = !locked && authInfo.role === "admin";
  for (const el of document.querySelectorAll("[data-admin='1']")) {
    el.classList.toggle("hidden", !isAdmin);
  }
  if (!isAdmin && ["site", "settings", "saves", "mods", "users"].includes(tab)) {
    location.hash = "#overview";
  }
}

async function checkAuth() {
  try {
    authInfo = await api("/api/auth/me");
  } catch { /* ignore */ }
  applyAuthUi();
  return !(authInfo.needs_setup || (authInfo.auth_required && authInfo.has_users && !authInfo.user));
}

async function doSetup(ev) {
  ev.preventDefault();
  const err = $("setup-err");
  err.classList.add("hidden");
  const username = $("setup-user").value.trim();
  const password = $("setup-pass").value;
  const password2 = $("setup-pass2").value;
  if (password !== password2) {
    err.textContent = tr("err_pass_match");
    err.classList.remove("hidden");
    return;
  }
  try {
    await api("/api/auth/setup", { body: { username, password, password2 } });
    $("setup-pass").value = $("setup-pass2").value = "";
    await checkAuth();
    showTab();
    refresh();
  } catch (e) {
    err.textContent = e.message || String(e);
    err.classList.remove("hidden");
  }
}

async function doLogin(ev) {
  ev.preventDefault();
  const err = $("login-err");
  err.classList.add("hidden");
  const username = $("login-user").value.trim();
  const password = $("login-pass").value;
  const website = $("login-hp").value;
  try {
    await api("/api/auth/login", { body: { username, password, website } });
    $("login-pass").value = "";
    await checkAuth();
    showTab();
    refresh();
  } catch (e) {
    err.textContent = e.message && e.message !== "invalid credentials" ? e.message : tr("login_failed");
    err.classList.remove("hidden");
  }
}

async function doLogout() {
  try { await api("/api/auth/logout", { body: {} }); } catch { /* ignore */ }
  await checkAuth();
}

async function loadUsers() {
  let r;
  try { r = await api("/api/users"); } catch (e) { return fail(e); }
  $("users-path").textContent = r.path || "";
  $("users-note").textContent = tr(r.users.length ? "users_note" : "users_note_open");
  const head = h("tr", {}, [tr("th_user"), tr("th_role"), ""].map((x) => h("th", {}, x)));
  const rows = r.users.map((u) => {
    const isSelf = authInfo.user === u.username;
    const roleSel = h("select", {
      disabled: isSelf,
      onchange: async (e) => {
        try {
          await api("/api/users", { body: { action: "role", username: u.username, role: e.target.value } });
          banner(tr("ban_user_role", { user: u.username }));
          loadUsers();
        } catch (err) { fail(err); loadUsers(); }
      },
    },
      h("option", { value: "admin", selected: u.role === "admin" }, tr("role_admin")),
      h("option", { value: "mod", selected: u.role === "mod" }, tr("role_mod")));
    return h("tr", {},
      h("td", { class: "mono" }, h("strong", {}, u.username)),
      h("td", {}, roleSel),
      h("td", { class: "actions" },
        h("button", { class: "small", onclick: () => changeUserPass(u.username) }, tr("btn_passwd")),
        h("button", { class: "small danger", disabled: isSelf, onclick: () => deleteUser(u.username) }, tr("btn_delete"))));
  });
  $("users").replaceChildren(h("thead", {}, head), h("tbody", {},
    rows.length ? rows : h("tr", {}, h("td", { class: "empty", colSpan: 3 }, tr("no_users")))));
}

async function addUser(ev) {
  ev.preventDefault();
  const username = $("user-name").value.trim();
  const password = $("user-pass").value;
  const role = $("user-role").value;
  const wasOpen = !authInfo.has_users;
  try {
    await api("/api/users", { body: { action: "add", username, password, role } });
    $("user-name").value = $("user-pass").value = "";
    if (wasOpen) {
      await checkAuth();
      banner(tr("ban_user_added_first", { user: username }));
      $("login-user").value = username;
      $("login-pass").focus();
    } else {
      banner(tr("ban_user_added", { user: username }));
      loadUsers();
    }
  } catch (e) { fail(e); }
}

async function changeUserPass(username) {
  const password = await ask(tr("ask_passwd", { user: username }),
    { ok: tr("btn_passwd"), input: { label: tr("pass_ph"), placeholder: "", type: "password" } });
  if (password === null) return;
  try {
    await api("/api/users", { body: { action: "passwd", username, password } });
    banner(tr("ban_user_passwd", { user: username }));
  } catch (e) { fail(e); }
}

async function deleteUser(username) {
  if (!await ask(tr("ask_del_user", { user: username }), { ok: tr("btn_delete"), danger: true })) return;
  try {
    await api("/api/users", { body: { action: "delete", username } });
    banner(tr("ban_user_deleted", { user: username }));
    loadUsers();
  } catch (e) { fail(e); }
}

// ---- bans ---------------------------------------------------------------------------------------
async function loadBans() {
  let r;
  try { r = await api("/api/bans"); } catch (e) { return fail(e); }
  $("bans-source").textContent = tr(r.source === "console" ? "bans_console" : "bans_file");
  const items = r.lines.filter((l) => !l.startsWith("#")).map((l) => {
    const entry = l.split("#")[0].trim();
    return h("li", {}, h("span", {}, l), h("button", { class: "small", onclick: () => unban(entry) }, tr("btn_unban")));
  });
  $("bans").replaceChildren(...(items.length ? items : [h("li", { class: "muted" }, tr("nobody_banned"))]));
}

async function unban(entry) {
  if (!await ask(tr("ask_unban", { entry }), { ok: tr("btn_unban") })) return;
  try { banner((await api("/api/bans", { body: { action: "remove", entry } })).reply); loadBans(); } catch (e) { fail(e); }
}

async function addBan(ev) {
  ev.preventDefault();
  const entry = $("ban-entry").value.trim(), note = $("ban-note").value.trim();
  try {
    banner((await api("/api/bans", { body: { action: "add", entry, note } })).reply);
    $("ban-entry").value = $("ban-note").value = "";
    loadBans();
  } catch (e) { fail(e); }
}

// ---- console ------------------------------------------------------------------------------------
const history = [];
let histPos = 0;

async function sendConsole(ev) {
  ev.preventDefault();
  const line = $("console-in").value.trim();
  if (!line) return;
  history.push(line);
  histPos = history.length;
  $("console-in").value = "";
  const out = $("console-out");
  out.append(h("span", { class: "cmd" }, `> ${line}\n`));
  try { out.append(`${await command(line)}\n`); } catch (e) { out.append(`${e.message}\n`); }
  out.scrollTop = out.scrollHeight;
}

function consoleKeys(ev) {
  if (ev.key === "ArrowUp" && histPos > 0) { histPos--; ev.target.value = history[histPos]; ev.preventDefault(); }
  if (ev.key === "ArrowDown") { histPos = Math.min(history.length, histPos + 1); ev.target.value = history[histPos] || ""; ev.preventDefault(); }
}

// ---- logs ---------------------------------------------------------------------------------------
async function loadLog() {
  const out = $("log-out");
  const atEnd = out.scrollTop + out.clientHeight >= out.scrollHeight - 30;
  try {
    const r = await api(`/api/log?source=${$("log-source").value}&lines=${$("log-lines").value}`);
    $("log-path").textContent = r.path || "";
    out.textContent = r.lines.join("\n") || tr("log_empty");
    if (atEnd) out.scrollTop = out.scrollHeight;
  } catch (e) { out.textContent = e.message; }
}

// ---- tabs and start-up --------------------------------------------------------------------------
const loaders = { site: loadSite, settings: loadSettings, saves: loadSaves, mods: loadMods, bans: loadBans, users: loadUsers, logs: loadLog };
let tab = "overview";

function showTab() {
  const want = location.hash.slice(1) || "overview";
  tab = $(`tab-${want}`) ? want : "overview";
  for (const a of document.querySelectorAll("#tabs a")) a.classList.toggle("active", a.getAttribute("href") === `#${tab}`);
  for (const s of document.querySelectorAll(".tab")) s.classList.toggle("active", s.id === `tab-${tab}`);
  $("savebar").classList.toggle("hidden", tab !== "settings" || changed.size + gameChanged.size === 0);
  if (loaders[tab]) loaders[tab]();
  if (tab === "console") $("console-in").focus();
}

document.addEventListener("DOMContentLoaded", () => {
  for (const btn of document.querySelectorAll(".lang-switch button[data-lang]")) {
    btn.onclick = () => applyLang(btn.dataset.lang);
  }
  applyLang(lang, false);
  askSetup();
  $("btn-start").onclick = () => serverAction("start");
  $("btn-stop").onclick = () => serverAction("stop");
  $("btn-restart").onclick = () => serverAction("restart");
  $("btn-kill").onclick = () => serverAction("kill");
  $("say-form").onsubmit = async (ev) => {
    ev.preventDefault();
    const text = $("say").value.trim();
    if (!text) return;
    try { banner(await command(`say ${text}`)); $("say").value = ""; } catch (e) { fail(e); }
  };
  $("site-apply").onclick = applySite;
  $("site-custom").oninput = () => {
    if ($("site-custom").value.trim()) for (const r of document.querySelectorAll("input[name=site]")) r.checked = false;
    renderSaves("");
  };
  $("settings-save").onclick = saveSettings;
  $("settings-revert").onclick = loadSettings;
  $("helper-form").onsubmit = saveHelperSettings;
  $("upload-form").onsubmit = upload;
  $("mod-upload-form").onsubmit = uploadMod;
  $("mods-bulk-enable").onclick = () => bulkToggleMods(true);
  $("mods-bulk-disable").onclick = () => bulkToggleMods(false);
  $("mods-bulk-delete").onclick = bulkDeleteMods;
  $("ban-form").onsubmit = addBan;
  $("user-form").onsubmit = addUser;
  $("login-form").onsubmit = doLogin;
  $("setup-form").onsubmit = doSetup;
  $("btn-logout").onclick = doLogout;
  $("console-form").onsubmit = sendConsole;
  $("console-in").onkeydown = consoleKeys;
  $("log-refresh").onclick = loadLog;
  $("log-source").onchange = loadLog;
  $("log-lines").onchange = loadLog;
  window.addEventListener("hashchange", showTab);
  window.addEventListener("beforeunload", (e) => { if (changed.size + gameChanged.size) e.preventDefault(); });
  checkAuth().then((ok) => {
    if (ok) {
      showTab();
      refresh();
    } else {
      $("login-user").focus();
    }
  });
  setInterval(() => {
    if (authInfo.needs_setup || (authInfo.auth_required && authInfo.has_users && !authInfo.user)) return;
    refresh();
    if (tab === "logs" && $("log-follow").checked) loadLog();
  }, 3000);
});
