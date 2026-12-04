#if __cplusplus != 201703L
#error "A dependency changed the unrelated application's C++ standard"
#endif
#if defined(THEKOGANS_UTIL_HAVE_XLIB) || defined(THEKOGANS_UTIL_TYPE_Static)
#error "A dependency leaked implementation definitions into the parent"
#endif
int main() {
    return 0;
}
