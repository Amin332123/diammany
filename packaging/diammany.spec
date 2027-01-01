# Diammany — AI for any computer. RPM spec for Fedora / RHEL family.
#
# This is a *binary* package: it wraps already-built programs, exactly like
# the existing .deb in scripts/package.sh. Build it with:
#
#     scripts/build-rpm.sh
#
# That script stages the built binaries (shell/target/release/diammany and
# build/engine-core) plus completions/, man/ and packaging/ files into an
# rpmbuild SOURCES directory and runs rpmbuild -bb on this spec.
# Running rpmbuild on this spec by hand also works if you first copy those
# same files into %%{_sourcedir} (see packaging/README.md).
#
# WHERE engine-core GOES, AND WHY:
# shell/src/client.rs find_core() looks for the C++ core in this order:
#   1. $DIAMMANY_CORE (or legacy $OUR_ENGINE_CORE)
#   2. <directory of the diammany executable>/engine-core
#   3. <directory of the diammany executable>/build/engine-core
#   4. ./engine-core, ./build/engine-core, then bare "engine-core" (PATH)
# It does NOT look in /usr/lib/diammany/ or ../libexec/. So both programs
# are installed side by side in /usr/bin (rule 2), matching the .deb.
# Do not move engine-core to /usr/lib/diammany/ until find_core() learns
# that path, or every chat/run/serve/bench will fail to find the core.

%global debug_package %{nil}
%global _build_id_links none

Name:           diammany
# scripts/build-rpm.sh passes --define "diammany_version X.Y.Z" (from the
# VERSION file if present); 0.4.0 is the fallback for a bare rpmspec parse.
Version:        %{?diammany_version}%{!?diammany_version:0.4.0}
# No %%{?dist} tag on purpose: installers/install.sh requests exactly
# diammany-<version>-1.x86_64.rpm, so a Fedora-built rpm must not come
# out as ...-1.fc41.x86_64.rpm (that 404s in the one-command installer).
Release:        1
Summary:        Local AI for old computers - professional terminal tool
# LICENSE in the repo root is proprietary ("all rights reserved"); it is
# installed with %license below. Fedora/EPEL submission would require an
# approved open licence instead - that is a business decision, not yet made.
License:        Proprietary
URL:            https://get.diammany.com
ExclusiveArch:  x86_64

# Prebuilt binaries staged by scripts/build-rpm.sh into %%{_sourcedir}.
# They are declared so rpmbuild knows they are inputs, not build outputs.
Source0:        diammany
Source1:        engine-core
Source2:        diammany.bash
Source3:        _diammany
Source4:        diammany.fish
Source5:        diammany.1
Source6:        diammany.desktop
Source7:        README.md
Source8:        demo.gguf
Source9:        LICENSE
Source10:       diammany.png

# Runtime needs are auto-detected from the ELF binaries (glibc symbols,
# libgcc_s.so.1 for the Rust shell). engine-core links libstdc++/libgcc
# statically (see CMakeLists.txt). Release binaries are built on
# Ubuntu 22.04, so the auto-detected glibc floor is 2.35.
# Bash completion is optional at runtime; recommend, don't require.
Recommends:     bash-completion

%description
Diammany runs local AI models on weak computers (8 GB RAM, 1-2 CPU cores,
no GPU). Check your PC (diammany doctor), see models with approximate
speed on your machine (diammany models), download one (diammany pull),
chat in the terminal (diammany chat), ask one question (diammany run),
or run an OpenAI-compatible API server with a link (diammany serve) that
Python and other apps can use. Private and offline after download.

Two programs work together: diammany (Rust app/server shell, the tool you
touch) and engine-core (C++20 generation brain, stays in the background).
They must stay in the same directory; this package installs both to
/usr/bin, plus an "engine" alias symlink for diammany.

%prep
# Nothing to unpack: sources are prebuilt binaries and text files.

%build
# Nothing to compile. Build the binaries first (scripts/package.sh or
# cargo + cmake), then run scripts/build-rpm.sh.

%install
rm -rf %{buildroot}
install -d %{buildroot}%{_bindir}
install -d %{buildroot}%{_datadir}/bash-completion/completions
install -d %{buildroot}%{_datadir}/zsh/site-functions
install -d %{buildroot}%{_datadir}/fish/vendor_completions.d
install -d %{buildroot}%{_mandir}/man1
install -d %{buildroot}%{_datadir}/applications
install -d %{buildroot}%{_docdir}/%{name}
install -d %{buildroot}%{_datadir}/%{name}
install -d %{buildroot}%{_datadir}/icons/hicolor/256x256/apps
install -d %{buildroot}%{_licensedir}/%{name}

install -m 0755 %{SOURCE0} %{buildroot}%{_bindir}/diammany
install -m 0755 %{SOURCE1} %{buildroot}%{_bindir}/engine-core
ln -s diammany %{buildroot}%{_bindir}/engine

install -m 0644 %{SOURCE2} %{buildroot}%{_datadir}/bash-completion/completions/diammany
install -m 0644 %{SOURCE3} %{buildroot}%{_datadir}/zsh/site-functions/_diammany
install -m 0644 %{SOURCE4} %{buildroot}%{_datadir}/fish/vendor_completions.d/diammany.fish
install -m 0644 %{SOURCE5} %{buildroot}%{_mandir}/man1/diammany.1
install -m 0644 %{SOURCE6} %{buildroot}%{_datadir}/applications/diammany.desktop
install -m 0644 %{SOURCE7} %{buildroot}%{_docdir}/%{name}/README.md
# Demo model where serve --demo looks: <exe-dir>/../share/diammany/.
install -m 0644 %{SOURCE8} %{buildroot}%{_datadir}/%{name}/demo.gguf
install -m 0644 %{SOURCE10} %{buildroot}%{_datadir}/icons/hicolor/256x256/apps/diammany.png
install -m 0644 %{SOURCE9} %{buildroot}%{_licensedir}/%{name}/LICENSE

%files
%{_bindir}/diammany
%{_bindir}/engine-core
%{_bindir}/engine
%{_datadir}/bash-completion/completions/diammany
%{_datadir}/zsh/site-functions/_diammany
%{_datadir}/fish/vendor_completions.d/diammany.fish
%{_mandir}/man1/diammany.1*
%{_datadir}/applications/diammany.desktop
%doc %{_docdir}/%{name}/README.md
%license %{_licensedir}/%{name}/LICENSE
%{_datadir}/%{name}/demo.gguf
%{_datadir}/icons/hicolor/256x256/apps/diammany.png

%changelog
* Fri Jan 01 2027 Diammany - 0.4.0-1
- RPM packaging for Fedora/RHEL: /usr/bin/diammany + /usr/bin/engine-core
  side by side (as find_core() requires), engine alias, bash/zsh/fish
  completions, man page, desktop entry, demo model, icon and licence.
