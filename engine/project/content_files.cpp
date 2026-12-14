#include "engine/project/content_files.h"

#include "engine/project/project_authoring_session.h"

#include <algorithm>
#include <stdexcept>
#include <windows.h>

namespace tajs::scene {
namespace fs = std::filesystem;
namespace {
bool same_path(fs::path const& a, fs::path const& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }

bool native_document(fs::path const& path) {
    return is_native_scene(path) || is_native_project(path) || same_path(path.extension(), L".tasset");
}

fs::path ordinary_path(NativeProject const& project, fs::path const& path) {
    auto const resolved = project.checked_content_path(path);
    bool const mount = std::ranges::any_of(project.content_mounts(), [&](auto const& root) { return same_path(resolved, root); });
    if (native_document(resolved) || mount) {
        throw std::invalid_argument("Use the asset command for native documents. Content roots cannot be changed here.");
    }
    return resolved;
}

void require_new_path(fs::path const& path) {
    if (fs::exists(path)) {
        throw std::invalid_argument("An item with that name already exists.");
    }
}

void validate_ordinary_tree(fs::path const& source) {
    for (auto const& item : fs::recursive_directory_iterator(source)) {
        auto const flags = GetFileAttributesW(item.path().c_str());
        if (native_document(item.path()) || flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT) != 0UL) {
            throw std::invalid_argument(
                "Use individual native document commands to duplicate or delete them. Folder operations cannot traverse links.");
        }
    }
}
} // namespace

fs::path content_file_name(std::optional<std::wstring> const& input) {
    auto const value = fs::path(input.value_or(L""));
    if (value.empty() || value != value.filename() || value == L"." || value == L"..") {
        throw std::invalid_argument("Enter a single file or folder name.");
    }
    return value;
}

ContentFileResult edit_content_file(ProjectAuthoringSession& session, ContentFileEdit const& edit) {
    auto* project = session.project();
    if (!project) {
        throw std::invalid_argument("Open a project to organize files.");
    }
    using enum ContentFileAction;
    if (edit.action == CreateFolder) {
        auto const destination = ordinary_path(*project, edit.path / content_file_name(edit.input));
        require_new_path(destination);
        project->edit_folder(destination, true);
        return {ContentFileOutcome::Changed};
    }
    auto const source = ordinary_path(*project, edit.path);
    if (edit.action == Open) {
        return {ContentFileOutcome::Open, source};
    }
    bool const directory = project->has_folder(source);
    if (directory && (edit.action == Delete || edit.action == Duplicate) &&
        std::ranges::any_of(project->asset_store().entries(),
                            [&](auto const& entry) { return project::native_files::relative_to(entry.path, source).has_value(); }))
        throw std::invalid_argument("Use individual native document commands to duplicate or delete assets.");
    if (edit.action == Delete) {
        if (directory) {
            if (fs::is_directory(source))
                validate_ordinary_tree(source);
            project->edit_folder(source, false);
        }
        fs::remove_all(source);
        return {ContentFileOutcome::Changed};
    }
    auto const target = edit.destination.empty() ? fs::path(edit.input.value_or(L"")) : edit.destination;
    auto const destination = ordinary_path(*project, edit.action == Move ? project->checked_content_path(target) / source.filename()
                                                                         : source.parent_path() / content_file_name(edit.input));
    if (destination == source) {
        return {ContentFileOutcome::Unchanged};
    }
    if (directory && (edit.action == Rename || edit.action == Move)) {
        session.relocate_content_folder(source, destination);
        return {ContentFileOutcome::RelocatedFolder, source, destination};
    }
    require_new_path(destination);
    if (directory) {
        auto const inside = destination.lexically_relative(source);
        if (!inside.empty() && *inside.begin() != L"..") {
            throw std::invalid_argument("A folder cannot be placed inside itself.");
        }
        if (!fs::is_directory(source)) {
            project->edit_folder(destination, true);
            return {ContentFileOutcome::Changed};
        }
        validate_ordinary_tree(source);
    }
    fs::create_directories(destination.parent_path());
    if (edit.action == Duplicate) {
        fs::copy(source, destination, directory ? fs::copy_options::recursive : fs::copy_options::none);
    } else {
        fs::rename(source, destination);
    }
    return {ContentFileOutcome::Changed};
}
} // namespace tajs::scene
