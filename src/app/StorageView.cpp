// Settings > Storage: what each game takes on disk, and freeing some of it.

#include "app/LauncherApp.hpp"

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace app {

using namespace launcher;

namespace {

const ImVec4 OriginalsColor(0.65f, 0.55f, 0.98f, 1.0f);
const ImVec4 DlcPackagesColor(0.93f, 0.47f, 0.75f, 1.0f);

struct StoragePart {
    const char* label;
    std::uint64_t GameStorage::*size;
    ImVec4 color;
};

std::vector<StoragePart> StorageParts() {
    return {{T("Game files"), &GameStorage::files, Accent},
            {T("Originals"), &GameStorage::originals, OriginalsColor},
            {T("DLC packages"), &GameStorage::dlcPackages, DlcPackagesColor},
            {T("Shader cache"), &GameStorage::shaderCache, Green},
            {T("Logs"), &GameStorage::logs, Red},
            {T("Saves and data"), &GameStorage::saves, Amber}};
}

bool SameDrive(const std::filesystem::path& a, const std::filesystem::path& b) {
#ifdef _WIN32
    return SDL_strcasecmp(ToUtf8(a.root_name()).c_str(), ToUtf8(b.root_name()).c_str()) == 0;
#else
    struct stat first{}, second{};
    return stat(a.c_str(), &first) == 0 && stat(b.c_str(), &second) == 0 && first.st_dev == second.st_dev;
#endif
}

}  // namespace

void LauncherApp::DrawStorage() {
    if (auto measured = storageLoader_.Take(); measured && measured->first == storageChange_) storage_ = std::move(measured->second);
    if (!storage_ && !storageLoader_.Running()) {
        std::vector<StoredGame> games;
        for (const auto& game : result_.games) games.push_back({game.metadata.titleId, game.metadata.name, game.location, game.home});
        storageLoader_.Start([this, change = storageChange_, layout = layout_, games = std::move(games)] { return std::pair(change, MeasureStorage(layout, games, storageStop_)); });
    }
    if (!storageError_.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(Red, "%s", (T("Not everything could be deleted: ") + storageError_).c_str());
        ImGui::PopTextWrapPos();
    }
    if (!storage_) {
        CardBlock("storage-wait", [&](float) { ImGui::TextColored(Dim, "%s", job_.Busy() && storageFreeing_ ? T("Deleting...") : T("Measuring...")); });
        return;
    }
    const auto parts = StorageParts();
    CardBlock("storage-total", [&](float inner) {
        const float s = scale_;
        GameStorage sum;
        for (const auto& game : *storage_) {
            for (const auto& part : parts) sum.*part.size += game.*part.size;
        }
        const auto total = sum.Total();
        // The free space only means something beside the bar when everything is on one drive.
        const auto games = GameFolders(settings_);
        bool oneDrive = !games.empty() && SameDrive(layout_.library, games.front()) && SameDrive(layout_.userdata, games.front());
        for (const auto& folder : games) oneDrive = oneDrive && SameDrive(folder, games.front());
        std::uint64_t free = 0;
        if (!games.empty()) {
            std::error_code error;
            const auto space = std::filesystem::space(games.front(), error);
            if (!error) free = space.available;
        }
        std::string line = Fmt(T("{0} used"), {FormatBytes(total)});
        if (free > 0) {
            const auto drive = ToUtf8(games.front().root_name());
            line += "  \xC2\xB7  " + (drive.empty() ? Fmt(T("{0} free"), {FormatBytes(free)}) : Fmt(T("{0} free on {1}"), {FormatBytes(free), drive}));
        }
        ImGui::TextUnformatted(line.c_str());
        ImGui::Dummy(ImVec2(0, 2 * s));

        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float height = 14.0f * s;
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(at, ImVec2(at.x + inner, at.y + height), ImGui::GetColorU32(Fade(Dim, 0.3f)), height * 0.5f);
        const double whole = static_cast<double>(total) + (oneDrive ? static_cast<double>(free) : 0.0);
        float x = at.x;
        for (const auto& part : parts) {
            const auto size = sum.*part.size;
            if (size == 0 || whole <= 0) continue;
            const float end = std::min(at.x + inner, x + std::max(1.0f, static_cast<float>(static_cast<double>(size) / whole) * inner));
            // Each part square, the row's own ends round.
            draw->PushClipRect(ImVec2(x, at.y), ImVec2(end, at.y + height), true);
            draw->AddRectFilled(at, ImVec2(at.x + inner, at.y + height), ImGui::GetColorU32(part.color), height * 0.5f);
            draw->PopClipRect();
            x = end;
        }
        ImGui::Dummy(ImVec2(inner, height + 4 * s));

        // The legend, on as many lines as it needs.
        const float dot = ImGui::GetTextLineHeight();
        float used = 0;
        for (const auto& part : parts) {
            const std::string text = std::string(part.label) + "  " + FormatBytes(sum.*part.size);
            const float need = dot + ImGui::CalcTextSize(text.c_str()).x;
            if (used > 0 && used + 18 * s + need <= inner) {
                ImGui::SameLine(0, 18 * s);
                used += 18 * s;
            } else {
                used = 0;
            }
            const ImVec2 p = ImGui::GetCursorScreenPos();
            draw->AddCircleFilled(ImVec2(p.x + 5 * s, p.y + dot * 0.5f), 4.5f * s, ImGui::GetColorU32(part.color));
            ImGui::Dummy(ImVec2(dot, dot));
            ImGui::SameLine(0, 0);
            ImGui::TextColored(Dim, "%s", text.c_str());
            used += need;
        }
    });
    CardBlock("storage-games", [&](float inner) {
        if (storage_->empty()) {
            ImGui::TextColored(Dim, "%s", T("No games yet."));
            return;
        }
        const auto& style = ImGui::GetStyle();
        const char* freeLabel = T("Free up...");
        const float button = ImGui::CalcTextSize(freeLabel).x + style.FramePadding.x * 2;
        // Logs and saves share a column, and so do originals and DLC packages, so the names keep
        // some room; the legend has them apart.
        struct Column {
            const char* label;
            std::uint64_t (*size)(const GameStorage&);
        };
        const Column columns[] = {{T("Files"), [](const GameStorage& game) { return game.files; }},
                                  {T("Kept"), [](const GameStorage& game) { return game.originals + game.dlcPackages; }},
                                  {T("Shaders"), [](const GameStorage& game) { return game.shaderCache; }},
                                  {T("Logs, saves"), [](const GameStorage& game) { return game.logs + game.saves; }},
                                  {T("Total"), [](const GameStorage& game) { return game.Total(); }}};
        constexpr int last = static_cast<int>(std::size(columns));
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(5.0f * scale_, style.CellPadding.y));
        const bool open = ImGui::BeginTable("games", last + 2, ImGuiTableFlags_Sortable | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_NoSavedSettings, ImVec2(inner, 0));
        ImGui::PopStyleVar();
        if (!open) return;
        ImGui::TableSetupColumn(T("Game"), ImGuiTableColumnFlags_WidthStretch);
        for (const auto& column : columns) {
            // Room for the arrow of the sorted column beside its name.
            const float width = std::max(ImGui::CalcTextSize(column.label).x + ImGui::GetFontSize() * 0.9f, ImGui::CalcTextSize("000.0 MiB").x);
            ImGui::TableSetupColumn(column.label, ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending | (&column == &columns[last - 1] ? ImGuiTableColumnFlags_DefaultSort : 0),
                                    width);
        }
        ImGui::TableSetupColumn("##free", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort, button);
        ImGui::TableHeadersRow();
        if (const auto* sort = ImGui::TableGetSortSpecs(); sort != nullptr && sort->SpecsCount > 0) {
            // Every time: a few dozen lines, and what is measured again comes in its own order.
            const int by = sort->Specs[0].ColumnIndex;
            const bool down = sort->Specs[0].SortDirection == ImGuiSortDirection_Descending;
            std::stable_sort(storage_->begin(), storage_->end(), [&](const GameStorage& a, const GameStorage& b) {
                if (by < 1 || by > last) return down ? b.name < a.name : a.name < b.name;
                const auto size = columns[by - 1].size;
                return down ? size(a) > size(b) : size(a) < size(b);
            });
        }
        int row = 0;
        for (const auto& game : *storage_) {
            ImGui::PushID(game.serial.empty() ? std::to_string(row).c_str() : game.serial.c_str());
            ++row;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            const std::string name = game.inLibrary ? game.name : Fmt(T("{0} (not in the library)"), {game.serial});
            ImGui::TextUnformatted(Elide(name, ImGui::GetContentRegionAvail().x).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", (name + (game.inLibrary && !game.serial.empty() ? "  \xC2\xB7  " + game.serial : std::string())).c_str());
            for (const auto& column : columns) {
                ImGui::TableNextColumn();
                const auto size = column.size(game);
                ImGui::TextColored(&column == &columns[last - 1] ? style.Colors[ImGuiCol_Text] : Dim, "%s", size == 0 ? "\xE2\x80\x93" : FormatBytes(size).c_str());
            }
            ImGui::TableNextColumn();
            const bool something = game.originals + game.dlcPackages + game.shaderCache + game.logs > 0 && IsTitleId(game.serial);
            ImGui::BeginDisabled(!something || job_.Busy() || session_ != nullptr);
            if (ImGui::Button(freeLabel)) {
                storageChoice_ = {};
                storageChoice_.shaderCache = game.shaderCache > 0;
                ImGui::OpenPopup("free up");
            }
            ImGui::EndDisabled();
            DrawFreeUp(game);
            ImGui::PopID();
            if (!storage_) break;  // freeing started
        }
        ImGui::EndTable();
    });
}

void LauncherApp::DrawFreeUp(const GameStorage& game) {
    if (!ImGui::BeginPopup("free up")) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
    ImGui::TextUnformatted(Fmt(T("Free up space of {0}"), {game.inLibrary ? game.name : game.serial}).c_str());
    ImGui::TextColored(Dim, "%s", T("The game and its saves stay. What you tick is deleted for good."));
    ImGui::Spacing();
    const auto choice = [&](const char* label, const char* note, std::uint64_t size, bool& chosen) {
        ImGui::BeginDisabled(size == 0);
        ImGui::Checkbox((std::string(label) + "  \xC2\xB7  " + FormatBytes(size)).c_str(), &chosen);
        ImGui::Indent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextColored(Dim, "%s", note);
        ImGui::Unindent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::EndDisabled();
    };
    choice(T("Shader cache"), T("AnyPS5 builds it again; the next start is slower."), game.shaderCache, storageChoice_.shaderCache);
    choice(T("Logs"), T("The log viewer and Make a report have nothing to show until the next run."), game.logs, storageChoice_.logs);
    choice(T("Originals"), T("The SELF files from before Convert SELF to ELF. Without them Restore original SELF files can't work."), game.originals, storageChoice_.originals);
    if (storageChoice_.originals) ImGui::TextColored(Amber, "%s", T("There is no other copy of these in the launcher."));
    choice(T("DLC packages"), T("Copies of the packages its DLC was installed from. Installed DLC stays; one you removed can only come back from a copy of your own."), game.dlcPackages, storageChoice_.dlcPackages);
    ImGui::Spacing();
    const auto chosen = storageChoice_;
    ImGui::BeginDisabled((!chosen.shaderCache && !chosen.logs && !chosen.originals && !chosen.dlcPackages) || job_.Busy() || session_ != nullptr);
    if (PrimaryButton(T("Delete"))) {
        storageFreeing_ = true;
        storageError_.clear();
        jobSerial_ = game.serial;  // no copy of the game starts meanwhile
        jobLocation_.clear();
        job_.Start(T("Free up space: ") + (game.inLibrary ? game.name : game.serial), false, [layout = layout_, serial = game.serial, chosen](JobControl&) {
            FreeStorage(layout, serial, chosen);
            return std::string(T("Done"));
        });
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

}  // namespace app
