/* Local i686 stdcall replacements. A null open result selects the game's skip path. */
unsigned __stdcall bink_noop4(unsigned a) { return 0; }
unsigned __stdcall bink_noop8(unsigned a, unsigned b) { return 0; }
unsigned __stdcall bink_noop12(unsigned a, unsigned b, unsigned c) { return 0; }
unsigned __stdcall bink_noop28(
    unsigned a, unsigned b, unsigned c, unsigned d, unsigned e, unsigned f, unsigned g)
{
    return 0;
}
