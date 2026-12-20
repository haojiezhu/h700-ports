#include "compat/petari_functional.hpp"
#include <algorithm>
#include <functional>
#include <stdexcept>

namespace {
struct Object {
    int value = 0;
    void tick() { ++value; }
    void set(int v) { value = v; }
    void copy(const int& v) { value = v; }
    bool equals(int v) const { return value == v; }
    bool empty() const { return value == 0; }
};
bool empty(const Object* object) { return object->empty(); }
void check(bool condition) { if (!condition) throw std::runtime_error("Petari callback contract"); }
}
int main() {
    namespace f = galaxy::compat;
    Object objects[3]; Object* pointers[] = {objects, objects + 1, objects + 2};
    std::for_each(std::begin(pointers), std::end(pointers), f::mem_fun(&Object::tick));
    f::for_each_array(std::begin(objects), std::end(objects), f::mem_func(&Object::tick));
    for (const auto& object : objects) check(object.value == 2);
    int value = 7;
    const f::binder2nd<f::mem_fun1_t<void,Object,int>,int> by_value(f::mem_func(&Object::set),value);
    const f::binder2nd<f::mem_fun1_ref_t<void,Object,const int&>,const int&> by_reference(
        f::mem_fun1_ref_t<void,Object,const int&>(&Object::copy),value);
    value = 11; by_value(pointers[0]); by_reference(objects[1]);
    check(objects[0].value == 7 && objects[1].value == 11);
    const f::binder2nd<f::const_mem_fun1_t<bool,Object,int>,int> equals(f::mem_func(&Object::equals),11);
    check(std::find_if(std::begin(pointers),std::end(pointers),equals) == pointers + 1);
    objects[2].value = 0;
    check(f::find_if_array(std::begin(objects),std::end(objects),f::mem_func(&Object::empty)) == objects + 2);
    check(std::find_if(std::begin(pointers),std::end(pointers),f::not1(f::ptr_fun(&empty))) == pointers);
    check(f::find_if_array(objects,objects,f::mem_func(&Object::empty)) == objects);
    check(std::mem_fn(&Object::equals)(objects[0],7));
}
