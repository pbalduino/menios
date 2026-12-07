# PATH completion

At command position (also after pipes and logical/sequence operators), a token
without `/` searches every PATH component and deduplicates names. Relative and
empty components use the current directory; missing/empty PATH uses `/bin`, as
command execution does. Arguments and explicit paths retain file completion;
if no PATH executable matches, command completion falls back to local entries.

FAT32 reports files as 0644 and lists short names in uppercase. Command candidates
therefore require an ELF64 little-endian x86-64 executable header, rather than
synthetic execute permission bits; prefix matching ignores ASCII case and retains
the actual listed name. This is a candidate filter, not full ELF validation.
The existing bounded candidate list, common-prefix extension and Tab cycling
are retained. Other executable formats need corresponding loader support first.
