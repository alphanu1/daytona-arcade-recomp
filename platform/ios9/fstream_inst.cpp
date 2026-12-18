// libc++ was built without filesystem support, which also drops its prebuilt <fstream> code.
// The headers declare these as "extern template", so define them here.
#include <fstream>
template class std::basic_filebuf<char>;
template class std::basic_ifstream<char>;
template class std::basic_ofstream<char>;
template class std::basic_fstream<char>;
