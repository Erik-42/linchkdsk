Name:           linchkdsk
Version:        1.0.0
Release:        1%{?dist}
Summary:        NTFS filesystem check and repair (Windows chkdsk compatible)
License:        MIT AND GPL-2.0-or-later
URL:            https://github.com/example/linchkdsk
Source0:        %{name}-%{version}.tar.gz
BuildRequires:  cmake, gcc, make, pkgconfig(libntfs-3g)
Requires:       ntfs-3g
%description
Linux reimplementation of the Windows chkdsk repair pipeline for NTFS:
MFT verification, directory indexes, $Secure, $Bitmap, $BadClus, journal
replay (delegated to ntfsrecover) and orphan recovery.
%prep
%setup -q
%build
%cmake -DCMAKE_BUILD_TYPE=Release
%cmake_build
%install
%cmake_install
%files
%{_bindir}/linchkdsk
%{_mandir}/man8/linchkdsk.8*
%{_datadir}/bash-completion/completions/linchkdsk
%license LICENSE
%changelog
* Fri Dec 12 2026 linchkdsk contributors - 1.0.0-1
- Initial release
