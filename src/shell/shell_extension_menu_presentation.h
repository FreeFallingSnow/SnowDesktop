#pragma once
#include "layout/item_location.h"
#include "ui/menu/modern_menu.h"
#include "ui/menu/menu_icon_render.h"
#include "shell_extension_diagnostics.h"
#include "shell_extension_service.h"
#include "shell_extension_menu_rows.h"
#include "shortcut_category_target.h"
#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <utility>
#include <shlobj.h>
#include <shlwapi.h>

namespace snowdesktop::shell_extensions
{
inline void AddMoreManagementAction(std::vector<modern_menu::Item> &items, UINT moreCommand,
                                    UINT manageCommand, std::wstring label)
{
    const auto more = std::find_if(items.begin(), items.end(),
                                   [=](const auto &item) { return item.command == moreCommand; });
    if (more == items.end())
        return;
    more->inlineAction = true;
    more->inlineGroup = moreCommand;
    more->measureInlineAction = true;
    modern_menu::Item manage;
    manage.command = manageCommand;
    manage.label = std::move(label);
    manage.inlineAction = true;
    manage.inlineGroup = moreCommand;
    manage.compactInlineAction = true;
    manage.measureInlineAction = true;
    items.insert(std::next(more), std::move(manage));
}
inline void MoveMoreToBottom(std::vector<modern_menu::Item> &items, UINT moreCommand)
{
    const auto anchor = std::find_if(items.begin(), items.end(), [=](const auto &item) {
        return moreCommand && item.command == moreCommand;
    });
    if (anchor == items.end())
        return;
    auto end = std::next(anchor);
    if (anchor->inlineAction && anchor->inlineGroup)
        while (end != items.end() && end->inlineAction && end->inlineGroup == anchor->inlineGroup)
            ++end;
    std::vector<modern_menu::Item> footer(std::make_move_iterator(anchor), std::make_move_iterator(end));
    items.erase(anchor, end);
    // Removing More may leave its old group empty. Preserve other groups.
    std::vector<modern_menu::Item> ordered;
    for (auto &item : items)
        if (!item.separator || (!ordered.empty() && !ordered.back().separator))
            ordered.push_back(std::move(item));
    if (!ordered.empty() && !ordered.back().separator)
    {
        modern_menu::Item divider;
        divider.separator = true;
        ordered.push_back(divider);
    }
    ordered.insert(ordered.end(), std::make_move_iterator(footer.begin()),
                   std::make_move_iterator(footer.end()));
    items = std::move(ordered);
}
inline void ConfigureMoreManagementRow(std::vector<modern_menu::Item> &items, UINT moreCommand,
                                       UINT manageCommand, std::wstring label, bool hidden)
{
    if (!hidden)
    {
        AddMoreManagementAction(items, moreCommand, manageCommand, std::move(label));
        MoveMoreToBottom(items, moreCommand);
        return;
    }
    std::erase_if(items, [=](const auto &item) {
        return (moreCommand && item.command == moreCommand) ||
            (manageCommand && item.command == manageCommand);
    });
    // Keep separators between surviving groups, without leaving an empty footer.
    std::vector<modern_menu::Item> visible;
    for (auto &item : items)
        if (!item.separator || (!visible.empty() && !visible.back().separator))
            visible.push_back(std::move(item));
    while (!visible.empty() && visible.back().separator)
        visible.pop_back();
    items = std::move(visible);
}
inline void InsertBeforeMore(std::vector<modern_menu::Item> &items,
                             const std::vector<modern_menu::Item> &additions, UINT moreCommand,
                             bool separateFallback = true)
{
    MoveMoreToBottom(items, moreCommand);
    if (additions.empty())
        return;
    const auto anchor = std::find_if(items.begin(), items.end(), [moreCommand](const auto &item) {
        return moreCommand && item.command == moreCommand;
    });
    if (anchor != items.end())
        items.insert(anchor, additions.begin(), additions.end());
    else
    {
        if (separateFallback && !items.empty() && !items.back().separator)
        {
            modern_menu::Item divider;
            divider.separator = true;
            items.push_back(divider);
        }
        items.insert(items.end(), additions.begin(), additions.end());
    }
}
// Caller owns this bridge for the entire synchronous custom menu.
class Presentation
{
  public:
    static constexpr UINT FirstCommand = 0x71000000;
    Presentation(const Request &source, Preferences prefs, std::wstring, std::wstring,
                 MenuService &service = SharedMenuService(), std::function<void(bool)> completed = {})
        : prefs_(std::move(prefs)), source_(source), normalSource_(source), originalSource_(source), service_(service), completed_(std::move(completed))
    {
        if (source.paths.empty() || !service_.MenuEnabled(source_, prefs_)) return;
        refreshState_ = prefs_.showAll && !source.background;
        auto view = service_.MenuDisplay(source_, prefs_);
        initialRevision_ = view.revision;
        cached_ = std::move(view.snapshot);
        contexts_ = view.contexts;
        bool normalNeeded = false;
        const unsigned candidates = contexts_ ? contexts_ : source.background || source.context == Context::Desktop
            ? ContextBit(source.context == Context::Desktop ? Context::Desktop : Context::FolderBackground) : 3u;
        for (int i = 0; i < 4; ++i) if (candidates & (1u << i))
            for (const auto &id : EffectiveShownIds(prefs_, static_cast<Context>(i)))
            {
                normalNeeded = true;
                refreshState_ |= StatePairForId(id) != nullptr;
            }
        if (cached_)
        {
            // Pin state is external to the shortcut's timestamp. Display the
            // ordinary warm rows immediately, but materialize state commands
            // only from this opening's fresh native query.
            std::erase_if(cached_->entries, [this](const auto &e) {
                return refreshState_ && StatePairForVerb(e.key);
            });
        }
        normalDone_ = !normalNeeded || (cached_.has_value() && !cachedOriginal_ && !refreshState_ &&
            !view.attributionPending);
        // Retire any prewarm already in flight as well: it may have captured
        // external pin state before this opening.
        if (normalNeeded)
        {
            if (refreshState_) service_.Invalidate(source_);
            service_.Query(source_, QueryPriority::Menu, refreshState_ || !view.error.empty());
        }
    }
    ~Presentation()
    {
        // The service may finish ordinary extension queries after the popup
        // closes. The built-in session owns tokens for this opening only.
        for (auto image : images_) DeleteObject(image);
    }
    void Attach(std::vector<modern_menu::Item> &items, modern_menu::Options &options, UINT moreCommand,
                UINT openCommand, std::wstring openWithLabel)
    {
        imageDpi_ = options.dpi ? options.dpi : USER_DEFAULT_SCREEN_DPI;
        MoveMoreToBottom(items, moreCommand);
        StartBuiltinFileMenu(items, openCommand, std::move(openWithLabel));
        if (builtinFilePending_ || builtinArchivePending_) AddBuiltinFilePlaceholders(items, moreCommand);
        if (cached_) UpdateNormal(items, cached_->entries, moreCommand, false, cachedOriginal_);
        if (!normalDone_)
        {
            const auto view = service_.MenuDisplay(normalSource_, prefs_, true);
            ShowRoots(items, view, moreCommand);
        }
        UpdateBuiltinFileDivider(items);
        if (!QueriesFinished())
        {
            options.pollItemsFinished = [this] { return QueriesFinished(); };
            options.pollItemsStablePrefix = true;
            options.pollPrefetchedSubmenus = true;
            options.pollItems = [this, moreCommand](
                const auto &current, bool canApply) -> std::optional<std::vector<modern_menu::Item>> {
                if (!canApply || QueriesFinished())
                {
                    // The existing query continues while UI changes are held.
                    // Missing/failed/slow results never start another query.
                    return {};
                }
                auto updated = current;
                bool progressed = PollBuiltinMenus(updated, moreCommand);
                if (!normalDone_)
                {
                    auto view = service_.MenuDisplay(normalSource_, prefs_, true);
                    if (view.pending) progressed |= ShowRoots(updated, view, moreCommand);
                    if (!view.pending)
                    {
                        if (view.snapshot && (!refreshState_ || (view.revision > initialRevision_ && view.error.empty())))
                        {
                            auto additions = std::move(view.snapshot->entries);
                            const bool warm = cached_.has_value();
                            std::erase_if(additions, [&](const auto &e) {
                                const auto *pair = StatePairForVerb(e.key);
                                return warm && !cachedOriginal_ && refreshState_ && !pair;
                            });
                            progressed |= UpdateNormal(updated, additions, moreCommand, false,
                                normalSource_.originalShortcutOnly, true);
                        }
                        progressed |= RemoveRoots(updated);
                        normalDone_ = !view.attributionPending;
                        progressed |= normalDone_;
                    }
                }
                if (progressed)
                {
                    UpdateBuiltinFileDivider(updated);
                    return updated;
                }
                return {};
            };
        }
    }
    bool Invoke(UINT command, POINT point, HWND owner = nullptr)
    {
        if (extractCommand_ && command == extractCommand_)
        {
            ExtractArchiveFromMenu(source_.paths.front(), owner, completed_);
            return true;
        }
        if (const auto found = builtinFileTokens_.find(command); found != builtinFileTokens_.end())
        {
            const auto& action = found->second;
            try { action.session->Invoke(action.token, point, owner); }
            catch (...) { if (completed_) completed_(false); }
            return true;
        }
        const auto found = commands_.find(command);
        if (found == commands_.end()) return false;
        const auto &query = originalCommands_.contains(command) ? originalSource_ : source_;
        service_.Execute(query,
            found->second, point, completed_, owner);
        return true;
    }

  private:
    bool QueriesFinished() const
    {
        return normalDone_ && !builtinFilePending_ && !builtinArchivePending_ && !openWithMenuPending_;
    }

    static bool CanPrepareOpenWith(const std::wstring &path)
    {
        const auto eligibleType = [](const wchar_t *extension) {
            return !item_location::IsLibraryAddress(extension) &&
                !PathIsExe(extension) && lstrcmpiW(extension, L".url") != 0 &&
                lstrcmpiW(extension, L".website") != 0 && lstrcmpiW(extension, L".appref-ms") != 0;
        };
        const auto *extension = PathFindExtensionW(path.c_str());
        if (!eligibleType(extension)) return false;
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
        if (lstrcmpiW(extension, L".lnk") != 0) return true;

        // Use only the path and attributes stored in the shortcut. The live
        // Shell query runs in the helper, where an offline target can wait.
        const auto link = category_collection_rules::LoadFileShellLink(path);
        wchar_t target[32768]{};
        WIN32_FIND_DATAW saved{};
        if (!link || link->GetPath(target, static_cast<int>(std::size(target)), &saved, SLGP_RAWPATH) != S_OK ||
            !target[0] || (saved.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            return false;
        return !item_location::IsLibraryAddress(target) &&
            eligibleType(PathFindExtensionW(saved.cFileName[0] ? saved.cFileName : target));
    }
    void StartBuiltinFileMenu(std::vector<modern_menu::Item> &items, UINT openCommand, std::wstring openWithLabel)
    {
        if (source_.background || source_.paths.empty()) return;
        builtinArchivePending_ = source_.paths.size() <= 256;
        builtinFilePending_ = source_.paths.size() == 1;
        const auto anchor = std::find_if(items.begin(), items.end(), [openCommand](const auto &item) {
            return openCommand && item.command == openCommand && item.enabled && !item.separator;
        });
        if (anchor == items.end() || source_.paths.size() != 1 || !CanPrepareOpenWith(source_.paths.front())) return;
        // The application list starts on the first poll after the menu paints.
        // Its STA and invocation tokens are independent of the other commands.
        openWithMenuPending_ = true;
        modern_menu::Item row;
        row.command = openWithCommand_ = ++nextCommand_;
        row.label = std::move(openWithLabel);
        row.glyph = presentation_detail::CommandGlyph("openwith");
        row.enabled = false;
        row.childrenPending = true;
        items.insert(std::next(anchor), std::move(row));
    }
    bool PollBuiltinMenus(std::vector<modern_menu::Item> &items, UINT moreCommand)
    {
        bool progressed = false;
        const auto pollBuiltin = [&](std::unique_ptr<Session>& session, bool& pending, bool archive) {
            if (!pending) return;
            if (!session)
            {
                Request request;
                request.paths = source_.paths;
                request.fileMenuScope = archive ? FileMenuScope::BuiltinArchive : FileMenuScope::Builtin;
                try { session = std::make_unique<Session>(request); }
                catch (...)
                {
                    MenuTrace(archive ? "builtin_file.archive" : "builtin_file.state", "query_unavailable");
                    pending = false;
                    CompleteBuiltinFileMenu(items, Reply{}, moreCommand, nullptr, archive);
                    progressed = true;
                    return;
                }
            }
            auto reply = session->Poll();
            if (reply)
            {
                pending = false;
                CompleteBuiltinFileMenu(items, *reply, moreCommand, session.get(), archive);
                if (!reply->ok) session.reset();
                progressed = true;
            }
        };
        pollBuiltin(builtinArchiveMenu_, builtinArchivePending_, true);
        pollBuiltin(builtinFileMenu_, builtinFilePending_, false);
        if (openWithMenuPending_)
        {
            if (!openWithMenu_)
            {
                Request request;
                request.paths = source_.paths;
                request.fileMenuScope = FileMenuScope::OpenWith;
                try { openWithMenu_ = std::make_unique<Session>(request); }
                catch (...)
                {
                    MenuTrace("builtin_file.open_with", "query_unavailable");
                    openWithMenuPending_ = false;
                    CompleteOpenWith(items, nullptr);
                    return true;
                }
            }
            if (auto reply = openWithMenu_->Poll())
            {
                openWithMenuPending_ = false;
                CompleteOpenWith(items, reply->ok && !reply->entries.empty() ? &reply->entries.front() : nullptr);
                if (!reply->ok) openWithMenu_.reset();
                progressed = true;
            }
        }
        return progressed;
    }
    static bool IsArchivePosition(presentation_detail::BuiltinFilePosition position)
    {
        using presentation_detail::BuiltinFilePosition;
        return position == BuiltinFilePosition::Compress || position == BuiltinFilePosition::Extract;
    }
    void AddBuiltinFilePlaceholders(std::vector<modern_menu::Item> &items, UINT moreCommand)
    {
        auto entries = BuildBuiltinFilePlaceholders(source_);
        std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
            return presentation_detail::BuiltinFilePositionForVerb(left.key) <
                presentation_detail::BuiltinFilePositionForVerb(right.key);
        });
        std::vector<modern_menu::Item> pendingRows;
        for (const auto& entry : entries)
        {
            const auto position = presentation_detail::BuiltinFilePositionForVerb(entry.key);
            auto label = presentation_detail::BuiltinFileLabel(entry.key);
            modern_menu::Item row;
            row.command = ++nextCommand_;
            row.label = std::move(label.text);
            row.accessKey = label.accessKey;
            if (const auto glyph = presentation_detail::BuiltinFileGlyph(entry.key)) row.glyph = glyph;
            row.builtinIcon = presentation_detail::BuiltinFileIcon(entry.key);
            row.enabled = false;
            row.childrenPending = true;
            builtinPlaceholders_.emplace(position, row.command);
            builtinRows_.emplace(row.command, position);
            pendingRows.push_back(std::move(row));
        }
        Insert(items, pendingRows, moreCommand, true);
    }
    void CompleteBuiltinFileMenu(std::vector<modern_menu::Item> &items, const Reply &reply, UINT moreCommand,
        Session* session, bool archive)
    {
        using presentation_detail::BuiltinFilePosition;
        std::multimap<BuiltinFilePosition, const Entry*> resolved;
        if (reply.ok && session)
        {
            for (const auto& entry : reply.entries)
            {
                const auto position = presentation_detail::BuiltinFilePositionForVerb(entry.key);
                if (IsArchivePosition(position) == archive && entry.enabled && (entry.token || !entry.children.empty()))
                    resolved.emplace(position, &entry);
            }
        }
        const auto removed = std::erase_if(items, [&](const auto& item) {
            if (item.separator && item.command == BuiltinFileDivider) return true;
            const auto row = builtinRows_.find(item.command);
            if (!item.childrenPending || row == builtinRows_.end() || IsArchivePosition(row->second) != archive)
                return false;
            builtinRows_.erase(row);
            return true;
        });
        std::vector<modern_menu::Item> rows;
        auto previous = BuiltinFilePosition::Other;
        for (const auto& [position, entry] : resolved)
        {
            // A folder shortcut can resolve Quick Access in the slot initially
            // reserved for a file favorite. Give each position one command ID.
            if (position != BuiltinFilePosition::Other && position == previous) continue;
            previous = position;
            const auto slot = builtinPlaceholders_.find(position);
            auto row = Convert({*entry}, {}, false, session, slot != builtinPlaceholders_.end() ? slot->second : 0);
            if (position == BuiltinFilePosition::Extract && source_.paths.size() == 1 &&
                entry->token && entry->children.empty())
            {
                extractCommand_ = row.front().command;
                builtinFileTokens_.erase(extractCommand_);
            }
            builtinRows_.emplace(row.front().command, position);
            rows.push_back(std::move(row.front()));
        }
        std::erase_if(builtinPlaceholders_, [archive](const auto& slot) { return IsArchivePosition(slot.first) == archive; });
        Insert(items, rows, moreCommand, true);
        std::vector<modern_menu::Item*> slots;
        std::vector<modern_menu::Item> ordered;
        for (auto& item : items)
            if (builtinRows_.contains(item.command))
            {
                slots.push_back(&item);
                ordered.push_back(std::move(item));
            }
        std::stable_sort(ordered.begin(), ordered.end(), [&](const auto& left, const auto& right) {
            return builtinRows_.at(left.command) < builtinRows_.at(right.command);
        });
        auto orderedRow = ordered.begin();
        for (auto* slot : slots) *slot = std::move(*orderedRow++);
        if (removed) presentation_detail::RemoveEmptySeparators(items);
    }
    void CompleteOpenWith(std::vector<modern_menu::Item> &items, const Entry* chooser)
    {
        if (!openWithCommand_) return;
        const auto row = std::find_if(items.begin(), items.end(), [this](const auto &item) {
            return !item.separator && item.command == openWithCommand_;
        });
        if (row == items.end()) return;
        if (chooser && chooser->enabled)
        {
            row->children = Convert(chooser->children, {}, false, openWithMenu_.get());
            presentation_detail::RemoveEmptySeparators(row->children);
            if (!row->children.empty() || chooser->token)
            {
                // An unassociated file has a chooser token, with no cascade.
                if (row->children.empty()) builtinFileTokens_.emplace(row->command, SessionCommand{openWithMenu_.get(), chooser->token});
                row->enabled = true;
                row->childrenPending = false;
                return;
            }
        }
        items.erase(row);
        openWithCommand_ = 0;
    }
    void UpdateBuiltinFileDivider(std::vector<modern_menu::Item> &items) const
    {
        const auto isExtension = [this](const auto &item) { return rowEntries_.contains(item.command); };
        const auto divider = std::find_if(items.begin(), items.end(), [](const auto &item) {
            return item.separator && item.command == BuiltinFileDivider;
        });
        if (divider != items.end())
        {
            const auto next = std::next(divider);
            if (!builtinRows_.empty() && next != items.end() && isExtension(*next)) return;
            items.erase(divider);
        }
        if (builtinRows_.empty()) return;
        const auto firstExtension = std::find_if(items.begin(), items.end(), isExtension);
        if (firstExtension != items.end() && firstExtension != items.begin() && !std::prev(firstExtension)->separator)
        {
            modern_menu::Item separator;
            separator.separator = true;
            separator.command = BuiltinFileDivider;
            items.insert(firstExtension, std::move(separator));
        }
    }
    bool ShowRoots(std::vector<modern_menu::Item> &items, const MenuView &view, UINT moreCommand)
    {
        if (cached_ || !view.roots || view.roots->entries.empty() || rootRevision_ == view.revision) return false;
        rootRevision_ = view.revision;
        return UpdateNormal(items, view.roots->entries, moreCommand, true);
    }
    bool RemoveRoots(std::vector<modern_menu::Item> &items)
    {
        if (rootCommands_.empty()) return false;
        std::erase_if(items, [&](const auto &item) {
            if (item.separator && item.command == BuiltinFileDivider) return true;
            if (!rootCommands_.contains(item.command)) return false;
            rowEntries_.erase(item.command);
            return true;
        });
        rootCommands_.clear();
        presentation_detail::RemoveEmptySeparators(items);
        return true;
    }
    // Rebind visible IDs to the fresh exact reference, including descendants
    // whose parent acquired registration metadata. Never relax execution lookup.
    void RebindRow(modern_menu::Item &next, const modern_menu::Item &previous,
                   const Entry &nextEntry, const Entry &previousEntry)
    {
        const auto reference = commands_.at(next.command);
        const bool original = originalCommands_.contains(next.command);
        commands_[previous.command] = reference;
        if (original) originalCommands_.insert(previous.command);
        else originalCommands_.erase(previous.command);
        next.command = previous.command;
        // Reuse identical artwork, not the first available image. A complete
        // result must be able to correct an interim icon, in either size direction.
        if (previous.image && (!next.image ||
            (std::tie(nextEntry.width, nextEntry.height, nextEntry.pixels, nextEntry.imageLogicalSize) ==
             std::tie(previousEntry.width, previousEntry.height, previousEntry.pixels, previousEntry.imageLogicalSize) &&
             SameImageDimensions(next.image, previous.image))))
            next.image = previous.image;
        std::set<UINT> used;
        for (size_t index = 0; index < next.children.size(); ++index)
        {
            auto &child = next.children[index];
            if (child.separator) continue;
            const auto &childReference = commands_.at(child.command);
            const auto old = std::find_if(previous.children.begin(), previous.children.end(), [&](const auto &candidate) {
                const auto found = commands_.find(candidate.command);
                return !candidate.separator && !used.contains(candidate.command) && found != commands_.end() &&
                    presentation_detail::SameDisplayReference(found->second.back(), childReference.back());
            });
            if (old != previous.children.end())
            {
                used.insert(old->command);
                RebindRow(child, *old, nextEntry.children[index],
                    previousEntry.children[static_cast<size_t>(std::distance(previous.children.begin(), old))]);
            }
        }
    }
    static bool IsOurCommand(UINT command)
    {
        return command >= FirstCommand && command < FirstCommand + 65536;
    }
    static bool SameImageDimensions(HBITMAP left, HBITMAP right)
    {
        BITMAP a{}, b{};
        return left && right && GetObjectW(left, sizeof(a), &a) && GetObjectW(right, sizeof(b), &b) &&
            a.bmWidth == b.bmWidth && a.bmHeight == b.bmHeight;
    }
    void Insert(std::vector<modern_menu::Item> &items, const std::vector<modern_menu::Item> &additions,
                UINT moreCommand, bool beforeExtensions = false)
    {
        if (additions.empty())
            return;
        const auto anchor = std::find_if(items.begin(), items.end(), [&](const auto &item) {
            return (moreCommand && item.command == moreCommand) ||
                (beforeExtensions && rowEntries_.contains(item.command));
        });
        if (anchor != items.end())
        {
            // Attach already established the host/footer boundary. Moving it
            // again here would create one separator per arriving query batch.
            items.insert(anchor, additions.begin(), additions.end());
            return;
        }
        if (!items.empty() && !items.back().separator &&
            std::none_of(items.begin(), items.end(), [this](const auto &item) {
                return !item.separator && item.command != openWithCommand_ && IsOurCommand(item.command);
            }))
        {
            modern_menu::Item divider;
            divider.separator = true;
            divider.command = FirstCommand;
            items.push_back(divider);
        }
        items.insert(items.end(), additions.begin(), additions.end());
    }
    bool UpdateNormal(std::vector<modern_menu::Item> &items, const std::vector<Entry> &entries,
                      UINT moreCommand, bool pending = false, bool original = false,
                      bool completeRoots = false)
    {
        bool changed = false;
        std::set<UINT> used;
        std::vector<modern_menu::Item> additions;
        for (const auto &entry : entries)
        {
            // Top-level extensions form one continuous section. Native
            // separators inside their submenus remain in the converted tree.
            if (entry.separator || (!source_.background && IsBuiltinFileVerb(entry.key))) continue;
            auto found = std::find_if(items.begin(), items.end(), [&](const auto &item) {
                const auto row = rowEntries_.find(item.command);
                return !used.contains(item.command) && row != rowEntries_.end() &&
                    originalCommands_.contains(item.command) == original &&
                    presentation_detail::SameDisplayEntry(row->second, entry);
            });
            if (found == items.end() && completeRoots)
            {
                // Only this query's non-executable preview may refine its
                // identity after materializing children/native fallbacks.
                // Complete rows from other sources never match by caption.
                found = std::find_if(items.begin(), items.end(), [&](const auto &item) {
                    return !used.contains(item.command) && rootCommands_.contains(item.command) &&
                        item.label == entry.label;
                });
            }
            if (found != items.end())
            {
                const auto command = found->command;
                used.insert(command);
                if (pending) continue; // A preview cannot downgrade a complete source row.
                const auto &previous = rowEntries_.at(command);
                auto merged = presentation_detail::MergeEntry(previous, entry, rootCommands_.contains(command));
                if (!rootCommands_.contains(command) && presentation_detail::SameEntry(previous, merged)) continue;
                auto converted = Convert({merged}, {}, original).front();
                RebindRow(converted, *found, merged, previous);
                *found = std::move(converted);
                rowEntries_[command] = std::move(merged);
                rootCommands_.erase(command);
                changed = true;
                continue;
            }
            auto converted = Convert({entry}, {}, original).front();
            converted.childrenPending = pending;
            rowEntries_[converted.command] = entry;
            if (pending) rootCommands_.insert(converted.command);
            additions.push_back(std::move(converted));
        }
        Insert(items, additions, moreCommand);
        if (changed || !additions.empty()) OrderRows(items);
        return changed || !additions.empty();
    }
    void OrderRows(std::vector<modern_menu::Item> &items)
    {
        std::vector<modern_menu::Item> roots;
        for (auto &item : items)
            if (rowEntries_.contains(item.command)) roots.push_back(std::move(item));
        std::stable_sort(roots.begin(), roots.end(), [&](const auto &left, const auto &right) {
            return presentation_detail::RootBefore(rowEntries_.at(left.command), rowEntries_.at(right.command));
        });
        auto root = roots.begin();
        for (auto &item : items)
            if (rowEntries_.contains(item.command)) item = std::move(*root++);
    }
    std::vector<modern_menu::Item> Convert(const std::vector<Entry> &entries,
                                           const CommandReference &parent = {}, bool original = false,
                                           Session* builtin = nullptr, UINT firstCommand = 0)
    {
        std::vector<modern_menu::Item> result;
        for (const auto &e : entries)
        {
            modern_menu::Item item;
            item.command = firstCommand ? std::exchange(firstCommand, 0u) : ++nextCommand_;
            CommandReference reference;
            if (builtin)
            {
                if (e.enabled && e.token) builtinFileTokens_.emplace(item.command, SessionCommand{builtin, e.token});
            }
            else
            {
                reference = AppendReference(parent, e);
                commands_[item.command] = reference;
                if (original) originalCommands_.insert(item.command);
                else originalCommands_.erase(item.command);
            }
            item.label = e.label;
            item.accessKey = e.accessKey;
            if (builtin)
            {
                auto label = presentation_detail::BuiltinFileLabel(e.key);
                if (!label.text.empty())
                {
                    item.label = std::move(label.text);
                    item.accessKey = label.accessKey;
                }
            }
            item.enabled = e.enabled;
            item.checked = e.checked;
            item.separator = e.separator;
            item.children = Convert(e.children, reference, original, builtin);
            const auto builtinGlyph = builtin ? presentation_detail::BuiltinFileGlyph(e.key) : nullptr;
            if (builtinGlyph)
            {
                item.glyph = builtinGlyph;
                item.builtinIcon = presentation_detail::BuiltinFileIcon(e.key);
            }
            else if (e.width > 0 && e.height > 0 && e.width <= 128 && e.height <= 128 &&
                e.pixels.size() == static_cast<size_t>(e.width * e.height * 4))
            {
                if (e.imageLogicalSize > 0 && e.imageLogicalSize <= 128)
                {
                    const menu_icon::ImageSourceView source{e.pixels.data(), e.pixels.size(),
                        static_cast<std::uint32_t>(e.width), static_cast<std::uint32_t>(e.height),
                        static_cast<std::uint32_t>(e.width * 4)};
                    if (auto image = menu_icon::CreateImageBitmap(source,
                        std::clamp(MulDiv(e.imageLogicalSize, static_cast<int>(imageDpi_), USER_DEFAULT_SCREEN_DPI), 1, 512)))
                    {
                        images_.push_back(image); item.image = image;
                    }
                }
                else
                {
                    BITMAPINFO info{};
                    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    info.bmiHeader.biWidth = e.width;
                    info.bmiHeader.biHeight = -e.height;
                    info.bmiHeader.biPlanes = 1;
                    info.bmiHeader.biBitCount = 32;
                    info.bmiHeader.biCompression = BI_RGB;
                    void *pixels = nullptr;
                    HBITMAP image = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
                    if (image && pixels)
                    {
                        memcpy(pixels, e.pixels.data(), e.pixels.size());
                        images_.push_back(image);
                        item.image = image;
                    }
                    else if (image)
                        DeleteObject(image);
                }
            }
            if (!item.image && !builtinGlyph && !e.separator)
            {
                const auto glyph = presentation_detail::CommandGlyph(e.key);
                item.glyph = glyph ? glyph : L"\uE9E9";
                if (StatePairForVerb(e.key)) item.builtinIcon = menu_icon::BuiltinIcon::Pin;
            }
            result.push_back(std::move(item));
        }
        return result;
    }
    Preferences prefs_;
    Request source_;
    Request normalSource_, originalSource_;
    MenuService &service_;
    std::function<void(bool)> completed_;
    std::unique_ptr<Session> builtinFileMenu_;
    std::unique_ptr<Session> builtinArchiveMenu_;
    std::unique_ptr<Session> openWithMenu_;
    std::map<presentation_detail::BuiltinFilePosition, UINT> builtinPlaceholders_;
    std::map<UINT, presentation_detail::BuiltinFilePosition> builtinRows_;
    struct SessionCommand { Session* session; UINT token; };
    std::map<UINT, SessionCommand> builtinFileTokens_;
    UINT openWithCommand_ = 0;
    UINT extractCommand_ = 0;
    bool builtinFilePending_ = false;
    bool builtinArchivePending_ = false;
    bool openWithMenuPending_ = false;
    unsigned contexts_ = 0;
    static constexpr UINT BuiltinFileDivider = FirstCommand + 1;
    UINT nextCommand_ = BuiltinFileDivider;
    UINT imageDpi_ = USER_DEFAULT_SCREEN_DPI;
    std::map<UINT, CommandReference> commands_;
    std::set<UINT> originalCommands_;
    std::map<UINT, Entry> rowEntries_;
    std::optional<Reply> cached_;
    bool refreshState_ = false;
    bool cachedOriginal_ = false;
    bool normalDone_ = true;
    std::uint64_t initialRevision_ = 0;
    std::vector<HBITMAP> images_;
    std::uint64_t rootRevision_ = UINT64_MAX;
    std::set<UINT> rootCommands_;
};
} // namespace snowdesktop::shell_extensions
