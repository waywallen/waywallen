export module waywallen.probe;
import :video;
import :worker;
import rstd;
import rstd.argparse;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::ffi::OsString;
using rstd::path::Path;
namespace ap    = rstd::argparse;
namespace probe = waywallen::probe;

auto parse_edge(ref<rstd::ffi::OsStr> value) -> Result<u32, ap::ValueError> {
    auto text = value.to_str();
    if (! text) return Err(ap::ValueError::InvalidUtf8());
    auto edge = rstd::from_str<u32>(*text);
    if (! edge || text->starts_with("+"_str) || *edge == u32() || *edge > probe::max_thumbnail_edge)
        return Err(ap::ValueError::Message(
            rstd::format("expected an integer between 1 and {}", probe::max_thumbnail_edge)));
    return Ok(*edge);
}

extern "C++" int main(int argc, char** argv) {
    if (argc == 1) return probe::run_worker();
    rstd::env::args_init(argc, argv);
    auto command = ap::Command::make("waywallen-probe"_str);
    command.about("With no arguments, process JSON media probe requests on stdin."_str);
    command.version(LITO_PKG_VERSION ""_str);
    auto help =
        rstd::format("Set the maximum thumbnail edge in pixels (1-{})", probe::max_thumbnail_edge);
    auto thumbnail =
        command.add_arg(ap::Arg<u32>::value("thumbnail"_str, ap::parse_with<u32>(parse_edge))
                            .long_name("thumbnail"_str)
                            .value_name("EDGE"_str)
                            .required()
                            .help(help.as_str()));
    auto path = [&](ref<str> name, ref<str> description) {
        return command.add_arg(ap::Arg<OsString>::value(name, ap::os_string_parser())
                                   .long_name(name)
                                   .value_name("PATH"_str)
                                   .required()
                                   .help(description));
    };
    const auto input  = path("input"_str, "Read a local video file"_str);
    const auto output = path("output"_str, "Write a JPEG to a new or empty file"_str);

    auto parser = rstd::move(command).build().unwrap();
    auto parsed = parser.parse_env();
    if (! parsed) {
        auto report = parser.render_error(parsed.unwrap_err());
        auto err    = rstd::io::stderr();
        (void)rstd::io::write_all(err, report.text().as_bytes());
        return report.exit_code().to_primitive();
    }
    if (parsed->is_Display()) {
        const auto& request = parsed->as_Display().request;
        rstd::io::println("{}", request.text().trim());
        return request.exit_code().to_primitive();
    }
    const auto& matches = parsed->as_Parsed().value;
    const auto  edge    = matches.get_one(thumbnail).unwrap().unwrap();
    const auto  source  = matches.get_one(input).unwrap().unwrap();
    const auto  target  = matches.get_one(output).unwrap().unwrap();
    return probe::thumbnail(*edge, ref<Path>(source->as_os_str()), ref<Path>(target->as_os_str()));
}
