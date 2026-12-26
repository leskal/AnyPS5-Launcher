// A game's settings window, and exporting or importing its settings.

#include "app/LauncherApp.hpp"

namespace app {

using namespace launcher;

void LauncherApp::RefreshGameFacts() {
    factsWanted_ = true;
    factsReady_ = false;
    StartGameFacts();
}

void LauncherApp::StartGameFacts() {
    if (!factsWanted_ || settingsSerial_.empty() || factsLoader_.Running()) return;
    factsWanted_ = false;
    factsLoader_.Start([layout = layout_, serial = settingsSerial_] {
        GameFacts facts;
        facts.serial = serial;
        try {
            const auto cache = layout.ShaderCache(serial);
            if (PathExists(cache)) facts.cacheSize = FolderSize(cache);
            facts.hasSaves = HasSaves(layout, serial);
            facts.backups = ListSaveBackups(layout, serial);
        } catch (const std::exception&) {
        }
        return facts;
    });
}

void LauncherApp::OpenGameSettings(const GameEntry& game) {
    settingsSerial_ = game.metadata.titleId;
    settingsName_ = game.metadata.name;
    gameSettings_ = LoadGameSettings(layout_.GameSettingsFile(settingsSerial_));
    gamePin_ = versions_.pins.count(settingsSerial_) ? versions_.pins.at(settingsSerial_) : std::string();
    cacheSize_.clear();
    hasSaves_ = false;
    backups_.clear();
    factsReady_ = false;
    RefreshGameFacts();
    gameSettingsError_.clear();
    RefreshDevices();
    openGameSettings_ = true;
}

void LauncherApp::ChoiceCombo(const char* id, std::string& value, std::initializer_list<std::pair<const char*, const char*>> choices) {
    const char* shown = choices.begin()->second;
    for (const auto& [stored, label] : choices) {
        if (value == stored) shown = label;
    }
    if (ImGui::BeginCombo(id, shown)) {
        for (const auto& [stored, label] : choices) {
            if (ImGui::Selectable(label, value == stored)) value = stored;
        }
        ImGui::EndCombo();
    }
}

void LauncherApp::DrawGameSettings() {
    if (openGameSettings_) {
        ImGui::OpenPopup("Game settings");
        openGameSettings_ = false;
    }
    FollowWindow(0.70f, 0.88f);
    if (!BeginDialog("Game settings")) return;
    const auto& style = ImGui::GetStyle();
    auto& g = gameSettings_;
    const std::string title = T("Game settings: ") + settingsName_;
    const std::string note = T("Applied at each start of ") + settingsSerial_ + T(" in profile ") + layout_.profile + T(". Unchanged settings use AnyPS5's defaults.");
    bool close = DialogHeader(title.c_str(), note.c_str());
    const float footer = ImGui::GetFrameHeight() * 1.3f + style.ItemSpacing.y * 3 + ImGui::GetTextLineHeightWithSpacing();
    BeginPadBody("game-settings-body", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_None, true);

    Section("display", T("Display"), nullptr, [&] {
        SettingRow(T("Screen"), T("F11 switches while playing."), [&] {
            int screen = g.screen.empty() ? 0 : 1;
            const char* labels[] = {T("Window"), T("Full screen")};
            if (Segmented("screen", labels, 2, screen)) g.screen = screen == 0 ? "" : "borderless";
        });
        int displays = 0;
        SDL_DisplayID* ids = SDL_GetDisplays(&displays);
        if (displays > 1) {
            SettingRow(T("Display"), T("Where the window opens."), [&] {
                std::string shown = g.displayIndex.empty() ? std::string(T("First display")) : T("Display ") + g.displayIndex;
                if (ImGui::BeginCombo("##display", shown.c_str())) {
                    if (ImGui::Selectable(T("First display"), g.displayIndex.empty())) g.displayIndex.clear();
                    for (int i = 0; i < displays; ++i) {
                        const char* name = SDL_GetDisplayName(ids[i]);
                        const std::string label = std::to_string(i) + ": " + (name != nullptr ? name : "display");
                        if (ImGui::Selectable(label.c_str(), g.displayIndex == std::to_string(i))) g.displayIndex = std::to_string(i);
                    }
                    ImGui::EndCombo();
                }
            });
        }
        SDL_free(ids);
        SettingRow(T("Resolution class the game sees"), T("Some games pick their render size from it. The window size never changes it."), [&] {
            ChoiceCombo("##resolution", g.outputResolution, {{"", T("The display's")}, {"1920x1080", "1080p"}, {"3840x2160", "2160p (4K)"}});
        });
        SettingRow(T("Picture shape"), T("Stretch fills an ultrawide screen, or any window, without black bars; things look wider."), [&] {
            int stretch = g.aspect == "stretch" ? 1 : 0;
            const char* labels[] = {T("The game's own"), T("Stretch")};
            if (Segmented("aspect", labels, 2, stretch)) g.aspect = stretch == 1 ? "stretch" : "";
        });
        SettingRow(T("Graphics card"), T("Which card this game runs on."), [&] {
            WantGraphicsCards();
            const auto& every = settings_.pc.graphicsCard;
            static const std::vector<std::string> none;
            DeviceCombo("##card", g.graphicsCard, cards_ ? *cards_ : none,
                        {{"", Fmt(T("As every game ({0})"), {every.empty() ? std::string(T("Automatic")) : every})}, {AutomaticCard, T("Automatic")}}, !cards_);
        });
        SettingRow(T("Vertical sync"), T("Off can tear; the two middle ones keep whole frames without waiting."), [&] {
            ChoiceCombo("##present", g.presentMode, {{"", T("On")}, {"fifo_latest_ready", T("Latest frame, no wait")}, {"mailbox", T("Mailbox, no wait")}, {"immediate", T("Off")}});
        });
        SettingRow(T("Frame rate limit"), T("Frames per second, like 30 or 59.94. Empty: no limit."), [&] {
            ImGui::InputTextWithHint("##fps", T("no limit"), &g.fpsLimit, ImGuiInputTextFlags_CharsDecimal);
            if (!ValidFpsLimit(g.fpsLimit)) ImGui::TextColored(Red, "%s", T("From 0.5 to 1000000, at most three decimals"));
        });
        SettingRow(T("Upscaling"), T("FSR 1 sharpens a picture smaller than the window; otherwise it does nothing."), [&] {
            int fsr = g.upscale == "fsr" ? 1 : 0;
            const char* labels[] = {T("Bilinear"), T("FSR 1")};
            if (Segmented("upscale", labels, 2, fsr)) g.upscale = fsr == 1 ? "fsr" : "";
            if (fsr == 1) {
                float sharpness = g.fsrSharpness.empty() ? 0.2f : static_cast<float>(std::atof(g.fsrSharpness.c_str()));
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##sharpness", &sharpness, 0.0f, 2.0f, T("sharpness %.1f (0 sharpest)"))) {
                    char text[16];
                    std::snprintf(text, sizeof(text), "%.1f", sharpness);
                    g.fsrSharpness = text;
                }
            }
        });
    });

    Section("version", T("AnyPS5 version"), T("Install and play this game with a version other than the selected one, for example one it's known to run on."), [&] {
        const auto* pinned = FindVersion(versions_, gamePin_);
        const std::string shown = pinned == nullptr ? T("The selected one (") + CurrentVersionLabel() + ")" : pinned->Label();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##pin", shown.c_str())) {
            if (ImGui::Selectable((T("The selected one (") + CurrentVersionLabel() + ")").c_str(), pinned == nullptr)) gamePin_.clear();
            for (const auto& entry : versions_.versions) {
                if (ImGui::Selectable(entry.Label().c_str(), entry.id == gamePin_)) gamePin_ = entry.id;
            }
            ImGui::EndCombo();
        }
        const auto current = versions_.pins.count(settingsSerial_) ? versions_.pins.at(settingsSerial_) : std::string();
        if (gamePin_ != current) ImGui::TextColored(Amber, "%s", T("After Save the game shows Reinstall: install it again to use this version."));
    });

    Section("overlay", T("Performance overlay"), T("Frames per second, frame times, memory; F10 cycles it while playing."), [&] {
        SettingRow(T("At start"), nullptr, [&] {
            int page = g.overlay.empty() ? 0 : g.overlay == "1" ? 1 : 2;
            const char* labels[] = {T("Off"), T("Page 1"), T("Page 2")};
            if (Segmented("overlay", labels, 3, page)) g.overlay = page == 0 ? "" : std::to_string(page);
        });
        SettingRow(T("Corner"), nullptr, [&] {
            ChoiceCombo("##corner", g.overlayPosition, {{"", T("Top left")}, {"tr", T("Top right")}, {"bl", T("Bottom left")}, {"br", T("Bottom right")}});
        });
    });

    Section("sound", T("Sound, vibration and language"), nullptr, [&] {
        SettingRow(T("Volume"), T("F5 and F6 change it while playing."), [&] {
            int volume = g.volume.empty() ? 100 : std::atoi(g.volume.c_str());
            if (ImGui::SliderInt("##volume", &volume, 0, 100, "%d%%")) g.volume = volume == 100 ? "" : std::to_string(volume / 5 * 5);
        });
        SettingRow(T("Mute when the game isn't in front"), nullptr, [&] { ImGui::Checkbox("##mute", &g.muteOnFocusLoss); });
        SettingRow(T("Controller vibration"), T("0 turns it off."), [&] {
            int rumble = g.rumble.empty() ? 100 : std::atoi(g.rumble.c_str());
            if (ImGui::SliderInt("##rumble", &rumble, 0, 100, "%d%%")) g.rumble = rumble == 100 ? "" : std::to_string(rumble);
        });
        SettingRow(T("Game language"), T("Instead of the profile's console language."), [&] {
            const std::string shown = g.language.empty() ? T("Profile's (") + LanguageLabel(profileSettings_.language) + ")" : LanguageLabel(g.language);
            if (ImGui::BeginCombo("##language", shown.c_str())) {
                if (ImGui::Selectable(T("Profile's"), g.language.empty())) g.language.clear();
                if (ImGui::Selectable(LanguageLabel("auto").c_str(), g.language == "auto")) g.language = "auto";
                if (ImGui::Selectable(LanguageLabel("launcher").c_str(), g.language == "launcher")) g.language = "launcher";
                for (const auto& item : ConsoleLanguages()) {
                    const auto value = std::to_string(item.number);
                    if (ImGui::Selectable(LanguageLabel(value).c_str(), g.language == value)) g.language = value;
                }
                ImGui::EndCombo();
            }
        });
    });

    Section("cache", T("Shader cache"), T("Compiled shaders, so later starts don't stutter. Safe to clear; it's rebuilt."), [&] {
        SettingRow(T("Keep a shader cache"), nullptr, [&] { ImGui::Checkbox("##cache", &g.shaderCache); });
        const auto cache = layout_.ShaderCache(settingsSerial_);
        const bool exists = !cacheSize_.empty();
        ImGui::BeginDisabled(!exists || session_ != nullptr);
        if (ImGui::Button(T("Clear shader cache"))) {
            ClearShaderCache(settingsSerial_);
            RefreshGameFacts();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextColored(Dim, "%s", !factsReady_ ? T("measuring...") : exists ? cacheSize_.c_str() : "empty");
    });

    Section("saves", T("Saves and trophies"), nullptr, [&] {
        const bool busy = session_ != nullptr || job_.Busy();
        ImGui::BeginDisabled(busy || !hasSaves_);
        if (ImGui::Button(T("Back up now"))) StartBackUpSaves(settingsSerial_);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(T("Open backups folder"))) OpenFolder(SaveBackupFolder(layout_, settingsSerial_));
        ImGui::SameLine();
        if (ImGui::Button(T("Refresh"))) RefreshGameFacts();
        if (!factsReady_) ImGui::TextColored(Dim, "%s", T("Looking for backups..."));
        else if (backups_.empty()) ImGui::TextColored(Dim, "%s", T("No backups yet."));
        for (const auto& backup : backups_) {
            ImGui::PushID(ToUtf8(backup.file).c_str());
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s", backup.created.c_str());
            ImGui::SameLine();
            ImGui::TextColored(Dim, "%s", FormatBytes(backup.size).c_str());
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(T("Restore")).x - ImGui::GetStyle().FramePadding.x * 2);
            ImGui::BeginDisabled(busy);
            if (ImGui::SmallButton(T("Restore"))) ImGui::OpenPopup("restore?");
            ImGui::EndDisabled();
            if (ImGui::BeginPopup("restore?")) {
                ImGui::Text(T("Put the saves and trophies of %s back?"), backup.created.c_str());
                ImGui::TextColored(Dim, "%s", T("What the profile has now is backed up first."));
                if (PrimaryButton(T("Restore"))) {
                    StartRestoreSaves(settingsSerial_, backup.file);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
    });

    Section("launch", T("Launch options"), T("For AnyPS5 options the launcher has no setting for, and arguments some games read. They come after the ones for every game in Settings > While playing."), [&] {
        SettingRow(T("Arguments"), T("Passed to the game. Quote a value with spaces: \"my value\"."), [&] { LaunchArgumentsField("##arguments", g.launch.arguments, ImGui::GetContentRegionAvail().x); });
        SettingRow(T("Variables"), T("Set for this game only. They win over the settings above and over the ones for every game."), [&] {
            LaunchVariablesField("variables", g.launch.variables, ImGui::GetContentRegionAvail().x);
        });
    });

    Section("share", T("Share"), T("One file with this game's settings and its own controls, to keep or give to someone."), [&] {
        ImGui::BeginDisabled(Picker().IsOpen());
        if (ImGui::Button(T("Export..."))) {
            exportPick_ = settingsSerial_ + ".anyps5game";
            Picker().SaveFile(window_, &exportPick_, T("AnyPS5 Launcher game settings"), "anyps5game");
        }
        ImGui::SameLine();
        if (ImGui::Button(T("Import..."))) Picker().OpenFile(window_, &importPick_, T("AnyPS5 Launcher game settings"), "anyps5game");
        ImGui::EndDisabled();
    });
    EndPadBody();

    if (!gameSettingsError_.empty()) ImGui::TextColored(Red, "%s", Elide(gameSettingsError_, ImGui::GetContentRegionAvail().x).c_str());
    else ImGui::TextColored(Dim, "%s", Elide(ToUtf8(layout_.GameSettingsFile(settingsSerial_)), ImGui::GetContentRegionAvail().x).c_str());
    ImGui::Spacing();
    if (ImGui::Button(T("Reset all"))) {
        const bool cache = g.shaderCache;
        g = {};
        g.shaderCache = cache;
    }
    const float buttonWidth = ImGui::GetFontSize() * 5.5f;
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    ImGui::SameLine(ImGui::GetContentRegionMax().x - buttonWidth * 2 - style.ItemSpacing.x);
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(buttonWidth, buttonHeight)))) close = true;
    ImGui::SameLine();
    if (PrimaryButton(T("Save"), ImVec2(buttonWidth, buttonHeight))) {
        try {
            if (!ValidFpsLimit(g.fpsLimit)) throw std::runtime_error(T("the frame rate limit isn't a number AnyPS5 takes"));
            if (const auto check = CheckVariables(g.launch.variables); check.problem != VariableProblem::None) throw std::runtime_error(VariableProblemText(check));
            g.launch.variables = UsableVariables(g.launch.variables);
            SaveGameSettings(layout_.GameSettingsFile(settingsSerial_), g);
            const auto current = versions_.pins.count(settingsSerial_) ? versions_.pins.at(settingsSerial_) : std::string();
            if (gamePin_ != current) {
                if (gamePin_.empty() || gamePin_ == settings_.anyps5Version) versions_.pins.erase(settingsSerial_);
                else versions_.pins[settingsSerial_] = gamePin_;
                SaveVersions(versionsRoot_, versions_);
            }
            message_ = Message{Green, T("Game settings saved"), settingsName_ + T(" uses them from its next start.")};
            close = true;
        } catch (const std::exception& failure) {
            gameSettingsError_ = ReadableText(failure.what());
        }
    }
    if (close) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void LauncherApp::ExportGameSettings(const std::filesystem::path& file) {
    try {
        auto target = file;
        if (target.extension() != ".anyps5game") target += ".anyps5game";
        std::ifstream controls(layout_.GameInputConfig(settingsSerial_), std::ios::binary);
        const std::string controlsText{std::istreambuf_iterator<char>(controls), std::istreambuf_iterator<char>()};
        const auto settingsFile = layout_.library / "export.tmp.json";
        auto shared = gameSettings_;
        shared.graphicsCard.clear();  // this PC's: the game wouldn't start where there's no such card
        SaveGameSettings(settingsFile, shared);
        std::ifstream settingsStream(settingsFile, std::ios::binary);
        const auto settings = nlohmann::json::parse(std::string(std::istreambuf_iterator<char>(settingsStream), std::istreambuf_iterator<char>()));
        settingsStream.close();
        std::error_code error;
        std::filesystem::remove(settingsFile, error);
        const nlohmann::json document = {{"format", "anyps5-launcher-game"}, {"version", 1}, {"titleId", settingsSerial_}, {"name", settingsName_},
                                         {"settings", settings}, {"controls", controlsText}};
        WriteFileAtomically(target, document.dump(2) + "\n");
        message_ = Message{Green, T("Exported"), ToUtf8(target)};
    } catch (const std::exception& failure) {
        gameSettingsError_ = T("Can't export: ") + ReadableText(failure.what());
    }
}

void LauncherApp::ImportGameSettings(const std::filesystem::path& file) {
    try {
        std::ifstream stream(file, std::ios::binary);
        const auto document = nlohmann::json::parse(std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()), nullptr, false);
        if (document.is_discarded() || !document.is_object() || document.value("format", "") != "anyps5-launcher-game") {
            throw std::runtime_error(ToUtf8(file.filename()) + T(" isn't an AnyPS5 Launcher game settings file"));
        }
        const auto from = document.value("titleId", "");
        if (document.contains("settings") && document["settings"].is_object()) {
            const auto temp = layout_.library / "import.tmp.json";
            WriteFileAtomically(temp, document["settings"].dump());
            const auto card = gameSettings_.graphicsCard;
            gameSettings_ = LoadGameSettings(temp);
            gameSettings_.graphicsCard = card;
            std::error_code error;
            std::filesystem::remove(temp, error);
        }
        if (document.contains("controls") && document["controls"].is_string() && !document["controls"].get<std::string>().empty()) {
            const auto parsed = ParseInputFile(document["controls"].get<std::string>());
            controlsName_ = settingsName_;
            controlsSerial_ = settingsSerial_;
            WriteInputFile(layout_.GameInputConfig(settingsSerial_), parsed, GameInputHeader());
        }
        gameSettingsError_.clear();
        message_ = Message{Green, T("Imported"), (from.empty() || from == settingsSerial_ ? std::string() : T("From ") + from + ". ") + T("The controls are saved; press Save to keep the settings.")};
    } catch (const std::exception& failure) {
        gameSettingsError_ = T("Can't import: ") + ReadableText(failure.what());
    }
}

std::string LauncherApp::VariableProblemText(const VariableCheck& check) {
    switch (check.problem) {
    case VariableProblem::NoName: return Fmt(T("The value {0} has no variable name"), {check.name});
    case VariableProblem::BadName: return Fmt(T("{0} isn't a variable name: use letters, digits and _, not starting with a digit"), {check.name});
    case VariableProblem::Locked: return Fmt(T("{0} is set by the launcher and can't be changed here"), {check.name});
    case VariableProblem::Twice: return Fmt(T("{0} is there twice"), {check.name});
    case VariableProblem::None: break;
    }
    return {};
}

void LauncherApp::LaunchArgumentsField(const char* id, std::string& arguments, float width) {
    if (MonoFont != nullptr) ImGui::PushFont(MonoFont, 0.0f);
    ImGui::SetNextItemWidth(width);
    ImGui::InputTextWithHint(id, "--aps5-report=off", &arguments);
    if (MonoFont != nullptr) ImGui::PopFont();
}

void LauncherApp::LaunchVariablesField(const char* id, LaunchVariables& variables, float width) {
    const auto& style = ImGui::GetStyle();
    const float remove = ImGui::GetFrameHeight();
    const float nameWidth = std::min((width - remove) * 0.5f, ImGui::GetFontSize() * 14.0f);
    const float valueWidth = width - nameWidth - remove - style.ItemSpacing.x * 2;
    ImGui::PushID(id);
    std::optional<std::size_t> removeAt;
    // The rows, then an empty one: typing in it adds a row with the same place, so
    // the field being typed in keeps its focus.
    for (std::size_t i = 0; i <= variables.size(); ++i) {
        const bool blank = i == variables.size();
        std::string newName, newValue;
        std::string& name = blank ? newName : variables[i].first;
        std::string& value = blank ? newValue : variables[i].second;
        ImGui::PushID(static_cast<int>(i));
        if (MonoFont != nullptr) ImGui::PushFont(MonoFont, 0.0f);
        ImGui::SetNextItemWidth(nameWidth);
        const bool nameChanged = ImGui::InputTextWithHint("##name", T("NAME"), &name, ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CharsNoBlank);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(valueWidth);
        const bool valueChanged = ImGui::InputTextWithHint("##value", T("value"), &value);
        if (MonoFont != nullptr) ImGui::PopFont();
        ImGui::SameLine();
        // A round x, like a dialog's close button.
        ImGui::BeginDisabled(blank);
        if (ImGui::InvisibleButton("##remove", ImVec2(remove, remove), ImGuiButtonFlags_EnableNav)) removeAt = i;
        const bool hovered = ImGui::IsItemHovered();
        ImGui::EndDisabled();
        const ImVec2 at = ImGui::GetItemRectMin();
        const ImVec2 end = ImGui::GetItemRectMax();
        auto* draw = ImGui::GetWindowDrawList();
        if (!blank) draw->AddCircleFilled(ImVec2((at.x + end.x) * 0.5f, (at.y + end.y) * 0.5f), remove * 0.5f, ImGui::GetColorU32(hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
        const float inset = remove * 0.34f;
        const ImU32 color = ImGui::GetColorU32(blank ? ImGuiCol_TextDisabled : hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled, blank ? 0.35f : 1.0f);
        draw->AddLine(ImVec2(at.x + inset, at.y + inset), ImVec2(end.x - inset, end.y - inset), color, 1.6f * scale_);
        draw->AddLine(ImVec2(end.x - inset, at.y + inset), ImVec2(at.x + inset, end.y - inset), color, 1.6f * scale_);
        if (hovered && !blank) ImGui::SetTooltip("%s", T("Remove"));
        ImGui::PopID();
        if (blank && (nameChanged || valueChanged) && (!newName.empty() || !newValue.empty())) variables.emplace_back(newName, newValue);
    }
    if (removeAt) variables.erase(variables.begin() + static_cast<std::ptrdiff_t>(*removeAt));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    if (const auto check = CheckVariables(variables); check.problem != VariableProblem::None) ImGui::TextColored(Red, "%s", VariableProblemText(check).c_str());
    else ImGui::TextColored(Dim, "%s", T("ANYPS5_LOG_FILE and the other folders the launcher sets can't be changed here."));
    ImGui::PopTextWrapPos();
    ImGui::PopID();
}

void LauncherApp::OpenPlayWithOptions(const GameEntry& game) {
    playWithLocation_ = ToUtf8(game.location);
    playWithName_ = game.metadata.name;
    // What the game would get now: every game's arguments, then its own.
    const auto own = LoadGameSettings(layout_.GameSettingsFile(game.metadata.titleId)).launch.arguments;
    playWithArguments_ = settings_.launch.arguments;
    if (!own.empty()) playWithArguments_ += (playWithArguments_.empty() ? "" : " ") + own;
    openPlayWith_ = true;
}

void LauncherApp::DrawPlayWithOptions() {
    if (openPlayWith_) {
        ImGui::OpenPopup("###play-with-options");
        openPlayWith_ = false;
    }
    const float s = scale_;
    const float font = ImGui::GetFontSize();
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(font * 38.0f, viewport->WorkSize.x - 40.0f * s), 0));
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * s);
    const bool open = ImGui::BeginPopupModal("###play-with-options", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(2);
    if (!open) return;
    bool close = DialogHeader(Fmt(T("Play {0} with options"), {playWithName_}).c_str(),
                              T("Only this start. The arguments saved in Game settings and Settings > While playing stay as they are; the variables are used as saved."));
    ImGui::Spacing();
    ImGui::TextUnformatted(T("Arguments"));
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    LaunchArgumentsField("##play-arguments", playWithArguments_, ImGui::GetContentRegionAvail().x);
    const bool enter = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
    ImGui::Spacing();
    const GameEntry* game = nullptr;
    for (const auto& entry : result_.games) {
        if (ToUtf8(entry.location) == playWithLocation_) game = &entry;
    }
    const std::string blocker = game == nullptr ? std::string(T("The game is gone from the library")) : PlayBlocker(*game);
    if (!blocker.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Red, "%s", blocker.c_str());
        ImGui::PopTextWrapPos();
    }
    const float buttonWidth = font * 5.5f;
    const float buttonHeight = ImGui::GetFrameHeight() * 1.3f;
    ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - buttonWidth * 2 - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::Button(T("Cancel"), FitLabel(T("Cancel"), ImVec2(buttonWidth, buttonHeight)))) close = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(!blocker.empty());
    if ((PrimaryButton(T("Play"), ImVec2(buttonWidth, buttonHeight)) || enter) && blocker.empty()) {
        Play(*game, playWithArguments_);
        close = true;
    }
    ImGui::EndDisabled();
    if (close) {
        playWithLocation_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace app
