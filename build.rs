fn main() {
    println!("cargo::rerun-if-changed=port");
    cc::Build::new()
        .cpp(true)
        .std("c++20")
        .opt_level(2)
        .include("port/include")
        // The library exports src/lib.rs's entry, which calls this one.
        .define("pengvin_mod_entry", "overkill_mod_entry")
        .flag("-fvisibility=hidden")
        .flag("-fvisibility-inlines-hidden")
        .file("port/overkill_pengvin.cpp")
        .compile("overkill_cpp");
    for arg in ["-Wl,-z,defs", "-Wl,-z,now"] {
        println!("cargo::rustc-cdylib-link-arg={arg}");
    }
}
