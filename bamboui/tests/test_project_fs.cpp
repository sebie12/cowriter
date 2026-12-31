#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/project_fs.hpp"

namespace fs = std::filesystem;
using namespace cowriter::project_fs;

namespace {

class TempProjectDir {
public:
    explicit TempProjectDir(const std::string& label) {
        static std::atomic<int> counter{0};
        const int unique_id = counter.fetch_add(1);
        path_ = fs::temp_directory_path() /
                ("cowriter-project-fs-test-" + label + "-" + std::to_string(unique_id));
        std::error_code ignore_error;
        fs::remove_all(path_, ignore_error);
        fs::create_directories(path_);
    }

    ~TempProjectDir() {
        std::error_code ignore_error;
        fs::remove_all(path_, ignore_error);
    }

    const fs::path& path() const noexcept { return path_; }
    std::string str() const { return path_.string(); }

    void write_bytes(const std::string& relative_path, const std::string& content) const {
        const fs::path full_path = path_ / relative_path;
        fs::create_directories(full_path.parent_path());
        std::ofstream stream(full_path, std::ios::binary | std::ios::trunc);
        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    void mkdir(const std::string& relative_path) const {
        fs::create_directories(path_ / relative_path);
    }

private:
    fs::path path_;
};

std::vector<std::string> entry_names(const std::vector<ProjectFileEntry>& entries) {
    std::vector<std::string> names;
    names.reserve(entries.size());
    for (const ProjectFileEntry& entry : entries) {
        names.push_back(entry.name);
    }
    return names;
}

std::vector<std::string> source_paths(const std::vector<ProjectSourceFile>& files) {
    std::vector<std::string> paths;
    paths.reserve(files.size());
    for (const ProjectSourceFile& file : files) {
        paths.push_back(file.relative_path);
    }
    return paths;
}

std::vector<std::string> tree_names(const std::vector<FileTreeNode>& nodes) {
    std::vector<std::string> names;
    names.reserve(nodes.size());
    for (const FileTreeNode& node : nodes) {
        names.push_back(node.name);
    }
    return names;
}

std::vector<std::string> manuscript_paths(const std::vector<ManuscriptFile>& files) {
    std::vector<std::string> paths;
    paths.reserve(files.size());
    for (const ManuscriptFile& file : files) {
        paths.push_back(file.relative_path);
    }
    return paths;
}

}  // namespace

TEST_CASE("lists top-level entries and finds latex files", "[project_fs]") {
    TempProjectDir temp("list-latex");
    temp.mkdir("chapters");
    temp.mkdir(".git");
    temp.write_bytes("Main.TEX", "");
    temp.write_bytes("notes.md", "");
    temp.write_bytes("chapters/intro.tex", "");
    temp.write_bytes(".git/x.tex", "");

    const FsResult<std::vector<ProjectFileEntry>> entries = list_project_files(temp.str());
    REQUIRE(entries.ok());
    REQUIRE(entry_names(*entries.value) ==
            std::vector<std::string>{".git", "chapters", "Main.TEX", "notes.md"});

    const FsResult<std::vector<ProjectSourceFile>> latex_files = list_latex_files(temp.str());
    REQUIRE(latex_files.ok());
    REQUIRE(source_paths(*latex_files.value) ==
            std::vector<std::string>{"chapters/intro.tex", "Main.TEX"});

    REQUIRE(!list_project_files("relative/dir").ok());
}

TEST_CASE("tree, main file detection, read/write, rename, delete, and traversal guards",
          "[project_fs]") {
    TempProjectDir temp("rw-tree");
    temp.mkdir("chapters");
    temp.mkdir("node_modules");
    temp.mkdir(".git");
    temp.write_bytes("node_modules/skip.tex", "\\begin{document}");
    temp.write_bytes(".git/skip.tex", "\\begin{document}");
    temp.write_bytes("commented.tex", "% \\begin{document}\nhello\n");
    temp.write_bytes("main.tex",
                     "\\documentclass{article}\n\\begin{document}\nhi\n\\end{document}\n");
    temp.write_bytes("chapters/intro.tex", "\\section{Intro}\n");
    temp.write_bytes("refs.bib", "@article{k, title={T}}\n");
    temp.write_bytes("bin.dat", std::string("\x00\x01\x02\x03", 4));

    const std::string root = temp.str();
    REQUIRE(is_latex_project(root));
    const FsResult<std::optional<std::string>> main_file = find_main_latex_file(root);
    REQUIRE(main_file.ok());
    REQUIRE(*main_file.value == "main.tex");

    REQUIRE(is_tex_file("chapters/intro.TEX"));
    REQUIRE(is_text_editable("refs.bib"));
    REQUIRE(!is_text_editable("fig.png"));
    REQUIRE(is_image_file("figs/plot.PNG"));
    REQUIRE(!is_image_file("main.tex"));

    const FsResult<std::vector<FileTreeNode>> tree = list_project_tree(root);
    REQUIRE(tree.ok());
    REQUIRE(tree_names(*tree.value) ==
            std::vector<std::string>{"chapters", "bin.dat", "commented.tex", "main.tex",
                                     "refs.bib"});
    REQUIRE(tree.value->at(0).children.size() == 1);
    REQUIRE(tree.value->at(0).children.at(0).relative_path == "chapters/intro.tex");

    // Traversal & validation guards
    REQUIRE(!read_project_file(root, "../etc/passwd").ok());
    REQUIRE(!read_project_file(root, "/etc/passwd").ok());
    const FsResult<std::string> binary_read = read_project_file(root, "bin.dat");
    REQUIRE(!binary_read.ok());
    REQUIRE(binary_read.error->find("Binary") != std::string::npos);
    REQUIRE(!write_project_file(root, "../escape.tex", "no").ok());

    // Create, write, read
    REQUIRE(create_project_dir(root, "sections/sub").ok());
    REQUIRE(create_project_file(root, "sections/sub/a.tex").ok());
    REQUIRE(!create_project_file(root, "sections/sub/a.tex").ok());
    REQUIRE(write_project_file(root, "sections/sub/a.tex", "hello").ok());
    const FsResult<std::string> content = read_project_file(root, "sections/sub/a.tex");
    REQUIRE(content.ok());
    REQUIRE(*content.value == "hello");

    // Rename file & directory + guards
    REQUIRE(rename_project_entry(root, "sections/sub/a.tex", "sections/sub/b.tex").ok());
    REQUIRE(!read_project_file(root, "sections/sub/a.tex").ok());
    REQUIRE(*read_project_file(root, "sections/sub/b.tex").value == "hello");
    REQUIRE(!rename_project_entry(root, "sections/sub/b.tex", "../escape.tex").ok());
    REQUIRE(!rename_project_entry(root, "sections", "sections/nested").ok());
    REQUIRE(!rename_project_entry(root, "sections/sub/b.tex", "main.tex").ok());
    REQUIRE(rename_project_entry(root, "sections/sub/b.tex", "moved/b.tex").ok());
    REQUIRE(*read_project_file(root, "moved/b.tex").value == "hello");

    // Delete & guards
    REQUIRE(delete_project_entry(root, "sections").ok());
    REQUIRE(delete_project_entry(root, "moved").ok());
    REQUIRE(!read_project_file(root, "moved/b.tex").ok());
    REQUIRE(!delete_project_entry(root, "..").ok());
}

TEST_CASE("symlink guards block traversal and mutation through symlinks", "[project_fs]") {
    TempProjectDir project("symlink-proj");
    TempProjectDir outside("symlink-out");
    outside.write_bytes("secret.tex", "top secret");
    project.write_bytes("safe.tex", "safe content");

    std::error_code link_error;
    fs::create_symlink(outside.path() / "secret.tex", project.path() / "leak.tex", link_error);
    if (link_error) {
        SUCCEED("Symlinks unavailable on this filesystem");
        return;
    }

    const std::string root = project.str();

    // Symlinks are skipped in tree and latex listings
    const FsResult<std::vector<FileTreeNode>> tree = list_project_tree(root);
    REQUIRE(tree.ok());
    REQUIRE(tree_names(*tree.value) == std::vector<std::string>{"safe.tex"});

    const FsResult<std::vector<ProjectSourceFile>> latex_files = list_latex_files(root);
    REQUIRE(latex_files.ok());
    REQUIRE(source_paths(*latex_files.value) == std::vector<std::string>{"safe.tex"});

    // Sandboxed operations reject symlink targets
    REQUIRE(!read_project_file(root, "leak.tex").ok());
    REQUIRE(!write_project_file(root, "leak.tex", "overwrite").ok());
    REQUIRE(!rename_project_entry(root, "leak.tex", "copied.tex").ok());
    REQUIRE(!delete_project_entry(root, "leak.tex").ok());

    // Outside file remains untouched
    std::ifstream outside_stream(outside.path() / "secret.tex");
    std::string outside_text((std::istreambuf_iterator<char>(outside_stream)),
                             std::istreambuf_iterator<char>());
    REQUIRE(outside_text == "top secret");
}

TEST_CASE("quick open search ranks matches and updates incrementally", "[project_fs]") {
    TempProjectDir temp("quick-open");
    temp.write_bytes("main.tex", "");
    temp.write_bytes("chapters/introduction.tex", "");
    temp.write_bytes("chapters/methodology.tex", "");
    temp.write_bytes("figs/architecture.png", "");
    temp.write_bytes("refs/main_refs.bib", "");

    const FsResult<ProjectFileIndex> index_result = ProjectFileIndex::from_root(temp.str());
    REQUIRE(index_result.ok());
    ProjectFileIndex index = *index_result.value;

    // Empty query returns all files sorted
    const std::vector<QuickOpenEntry> all_entries = index.search("", 10);
    REQUIRE(all_entries.size() == 5);

    // Exact filename beats substring match in another filename
    const std::vector<QuickOpenEntry> main_hits = index.search("main.tex", 10);
    REQUIRE(!main_hits.empty());
    REQUIRE(main_hits.front().relative_path == "main.tex");

    // Fuzzy subsequence matching works
    const std::vector<QuickOpenEntry> fuzzy_hits = index.search("mth", 10);
    REQUIRE(!fuzzy_hits.empty());
    REQUIRE(fuzzy_hits.front().relative_path == "chapters/methodology.tex");

    // Path substring match works
    const std::vector<QuickOpenEntry> path_hits = index.search("figs/arch", 10);
    REQUIRE(path_hits.size() == 1);
    REQUIRE(path_hits.front().relative_path == "figs/architecture.png");

    // max_results limit is respected
    REQUIRE(index.search("", 2).size() == 2);
    REQUIRE(index.search("e", 0).empty());

    // Incremental upsert, rename (including directory prefix), and remove
    index.upsert("chapters/results.tex");
    REQUIRE(index.search("results", 5).size() == 1);
    REQUIRE(index.search("results", 5).front().relative_path == "chapters/results.tex");

    index.rename("chapters", "sections");
    const std::vector<QuickOpenEntry> moved_hits = index.search("sections/intro", 5);
    REQUIRE(moved_hits.size() == 1);
    REQUIRE(moved_hits.front().relative_path == "sections/introduction.tex");

    index.remove("sections");
    REQUIRE(index.search("methodology", 5).empty());
    REQUIRE(index.search("results", 5).empty());

    // Convenience free function works against root
    const FsResult<std::vector<QuickOpenEntry>> root_hits =
        search_project_files(temp.str(), "intro", 5);
    REQUIRE(root_hits.ok());
    REQUIRE(root_hits.value->size() == 1);
    REQUIRE(root_hits.value->front().relative_path == "chapters/introduction.tex");
}

TEST_CASE("rejects oversized and invalid utf8 files", "[project_fs]") {
    TempProjectDir temp("limits");
    temp.write_bytes("invalid.tex", std::string("\xFF\xFE\xFD", 3));
    const FsResult<std::string> invalid_result = read_project_file(temp.str(), "invalid.tex");
    REQUIRE(!invalid_result.ok());
    REQUIRE(invalid_result.error->find("UTF-8") != std::string::npos);

    const std::string oversized(kMaxEditableBytes + 1, 'a');
    temp.write_bytes("big.tex", oversized);
    const FsResult<std::string> big_result = read_project_file(temp.str(), "big.tex");
    REQUIRE(!big_result.ok());
    REQUIRE(big_result.error->find("2 MB") != std::string::npos);
}

TEST_CASE("resolves assets, includes, and first heading title", "[project_fs]") {
    TempProjectDir temp("assets");
    temp.write_bytes("Figuras/plot.png", std::string("\x89PNG", 4));
    temp.write_bytes("Capitulos/intro.tex",
                     "% \\chapter{Fake}\n\\chapter{Introdu\\c{c}\\~{a}o}\nBody");
    temp.write_bytes("main.tex", "\\input{Capitulos/intro}\n");

    const std::string root = temp.str();
    REQUIRE(resolve_project_asset(root, "Figuras/plot").has_value());
    REQUIRE(resolve_project_asset(root, "plot.png").has_value());
    REQUIRE(resolve_project_asset(root, "plot").has_value());
    REQUIRE(!resolve_project_asset(root, "../secret.png").has_value());
    REQUIRE(!resolve_project_asset(root, "main.tex").has_value());

    REQUIRE(resolve_included_tex(root, "main.tex", "Capitulos/intro") ==
            "Capitulos/intro.tex");
    REQUIRE(resolve_included_tex(root, "Capitulos/other.tex", "intro") ==
            "Capitulos/intro.tex");
    REQUIRE(!resolve_included_tex(root, "main.tex", "../outside").has_value());

    REQUIRE(first_heading_title(root, "Capitulos/intro.tex") == "Introdução");
}

TEST_CASE("finds or creates bib files", "[project_fs]") {
    {
        TempProjectDir temp("bib-decl");
        temp.write_bytes("main.tex",
                         "\\begin{document}\n\\bibliography{bibliografia}\n\\end{document}\n");
        temp.write_bytes("bibliografia.bib", "@article{a, title={A}}\n");
        temp.write_bytes("other.bib", "");

        const FsResult<BibFileResult> result = find_or_create_bib_file(temp.str());
        REQUIRE(result.ok());
        REQUIRE(result.value->relative_path == "bibliografia.bib");
        REQUIRE(!result.value->created);
    }

    {
        TempProjectDir temp("bib-exist");
        temp.write_bytes("main.tex", "\\begin{document}\nHi\n\\end{document}\n");
        temp.write_bytes("sub/custom.bib", "");

        const FsResult<BibFileResult> result = find_or_create_bib_file(temp.str());
        REQUIRE(result.ok());
        REQUIRE(result.value->relative_path == "sub/custom.bib");
        REQUIRE(!result.value->created);
    }

    {
        TempProjectDir temp("bib-create");
        temp.write_bytes("paper/main.tex",
                         "\\begin{document}\n\\bibliography{../outside}\n\\end{document}\n");

        const FsResult<BibFileResult> created = find_or_create_bib_file(temp.str());
        REQUIRE(created.ok());
        REQUIRE(created.value->relative_path == "paper/references.bib");
        REQUIRE(created.value->created);
        REQUIRE(fs::is_regular_file(temp.path() / "paper/references.bib"));

        const FsResult<BibFileResult> second = find_or_create_bib_file(temp.str());
        REQUIRE(second.ok());
        REQUIRE(second.value->relative_path == "paper/references.bib");
        REQUIRE(!second.value->created);
    }
}

TEST_CASE("resolves project images from ancestors, graphicspath, svg, and fallback",
          "[project_fs]") {
    TempProjectDir temp("images");
    temp.write_bytes("slides/logo.png", std::string("\x89PNG", 4));
    temp.write_bytes("custom_figs/chart.svg", "<svg></svg>");
    temp.write_bytes("deep/dir/diagram.jpg", std::string("\xFF\xD8\xFF", 3));

    const std::string root = temp.str();
    const auto logo = resolve_project_image(root, "slides/nested/talk.tex", {}, "logo.png");
    REQUIRE(logo.has_value());
    REQUIRE(logo->filename() == "logo.png");

    const auto chart =
        resolve_project_image(root, "main.tex", {"./custom_figs/"}, "chart");
    REQUIRE(chart.has_value());
    REQUIRE(chart->filename() == "chart.svg");

    const auto diagram = resolve_project_image(root, "main.tex", {}, "diagram.jpg");
    REQUIRE(diagram.has_value());
    REQUIRE(diagram->filename() == "diagram.jpg");

    REQUIRE(!resolve_project_image(root, "main.tex", {}, "../secret.png").has_value());
}

TEST_CASE("lists bib files and finds uncommented labels", "[project_fs]") {
    TempProjectDir temp("labels");
    temp.mkdir(".git");
    temp.write_bytes("b.bib", "");
    temp.write_bytes("sub/a.bib", "");
    temp.write_bytes(".git/hidden.bib", "");
    temp.write_bytes("main.tex",
                     "% \\label{sec:intro}\n\\section{Intro}\n\\label{sec:intro}\n");

    const std::string root = temp.str();
    const FsResult<std::vector<std::string>> bibs = list_bib_files(root);
    REQUIRE(bibs.ok());
    REQUIRE(*bibs.value == std::vector<std::string>{"b.bib", "sub/a.bib"});

    const std::string source =
        "% \\label{sec:intro}\n\\labelx{sec:intro}\n\\label { sec:intro }\n";
    const std::size_t expected = source.find("\\label { sec:intro }");
    REQUIRE(find_label_in_source(source, "sec:intro") == expected);
    REQUIRE(!find_label_in_source("% \\label{sec:intro}\n", "sec:intro").has_value());

    const std::optional<LabelLocation> located = find_label_in_project(root, "sec:intro");
    REQUIRE(located.has_value());
    REQUIRE(located->relative_path == "main.tex");
    REQUIRE(located->byte_offset == 36);
}

TEST_CASE("groups manuscript tex and images and hides aux files", "[project_fs]") {
    TempProjectDir temp("groups");
    temp.write_bytes(
        "main.tex",
        "\\documentclass{report}\n\\begin{document}\n"
        "\\input{resumo}\n\\input{chapters/b_custom}\n\\input{chapters/a_cap}\n"
        "\\input{conclusao}\n\\input{anexo_a}\n\\end{document}\n");
    temp.write_bytes("resumo.tex", "Resumo");
    temp.write_bytes("conclusao.tex", "Conclusao");
    temp.write_bytes("chapters/b_custom.tex", "\\chapter{First}");
    temp.write_bytes("chapters/a_cap.tex", "\\chapter{Second}");
    temp.write_bytes("anexo_a.tex", "Anexo");
    temp.write_bytes("notes.tex", "Notes");
    temp.write_bytes("style.sty", "");
    temp.write_bytes("refs.bib", "");
    temp.write_bytes("main.aux", "");
    temp.write_bytes("figs/plot.png", std::string("\x89PNG", 4));

    const std::string root = temp.str();
    const FsResult<std::vector<FileTreeNode>> tree = list_project_tree(root);
    REQUIRE(tree.ok());
    const ManuscriptGroups groups = group_manuscript_files(root, *tree.value);

    REQUIRE(manuscript_paths(groups.overview) ==
            std::vector<std::string>{"resumo.tex", "conclusao.tex"});
    REQUIRE(manuscript_paths(groups.chapters) ==
            std::vector<std::string>{"chapters/b_custom.tex", "chapters/a_cap.tex"});
    REQUIRE(manuscript_paths(groups.indices_and_annexes) ==
            std::vector<std::string>{"anexo_a.tex"});
    REQUIRE(manuscript_paths(groups.images) ==
            std::vector<std::string>{"figs/plot.png"});
    REQUIRE(manuscript_paths(groups.other) ==
            std::vector<std::string>{"main.tex", "notes.tex"});

    REQUIRE(groups.group_for_path("chapters/a_cap.tex") == ManuscriptGroupKind::Chapters);
    REQUIRE(!groups.group_for_path("style.sty").has_value());
    REQUIRE(resolve_project_image_path(root, "figs/plot.png").ok());
    REQUIRE(!resolve_project_image_path(root, "main.tex").ok());
}

TEST_CASE("find_main_latex_file always prefers shallowest document over larger nested files",
          "[project_fs]") {
    TempProjectDir temp("main-depth");
    temp.write_bytes(
        "main.tex",
        "\\documentclass{report}\n\\begin{document}\n\\input{Capitulos/intro}\n\\end{document}\n");
    std::string large_slides =
        "\\documentclass{beamer}\n\\begin{document}\n";
    for (int slide_index = 0; slide_index < 40; ++slide_index) {
        large_slides += "\\begin{frame}{Slide}\\item Content line for presentation.\\end{frame}\n";
    }
    large_slides += "\\end{document}\n";
    temp.write_bytes("Apresentação/main.tex", large_slides);

    const FsResult<std::optional<std::string>> main_file = find_main_latex_file(temp.str());
    REQUIRE(main_file.ok());
    REQUIRE(main_file.value.has_value());
    REQUIRE(*main_file.value == "main.tex");

    // At the same depth, the larger \begin{document} file wins.
    TempProjectDir same_depth_temp("main-same-depth");
    same_depth_temp.write_bytes(
        "short.tex",
        "\\documentclass{article}\n\\begin{document}\nShort.\n\\end{document}\n");
    same_depth_temp.write_bytes(
        "thesis.tex",
        "\\documentclass{report}\n\\begin{document}\n"
        "A much longer root document with multiple chapters and sections.\n\\end{document}\n");

    const FsResult<std::optional<std::string>> same_depth_main =
        find_main_latex_file(same_depth_temp.str());
    REQUIRE(same_depth_main.ok());
    REQUIRE(same_depth_main.value.has_value());
    REQUIRE(*same_depth_main.value == "thesis.tex");
}
