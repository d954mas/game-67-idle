#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "garment/garment.h"
#include "unity.h"

#include "garment_asset_fixture.gen.h"

void setUp(void) {}
void tearDown(void) {}

static uint8_t *read_file(const char *path, uint32_t *size, size_t shift) {
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    fseek(f, 0, SEEK_END);
    *size = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc(*size + shift);
    TEST_ASSERT_NOT_NULL(data);
    TEST_ASSERT_EQUAL_UINT32(*size, (uint32_t)fread(data + shift, 1, *size, f));
    fclose(f);
    return data;
}

static void same_piece(const GarmentAsset *e, const GarmentAsset *v) {
    TEST_ASSERT_EQUAL_STRING(e->id, v->id);
    const ClothMesh *em = e->mesh, *vm = v->mesh;
    const size_t n = (size_t)em->vertices;
    TEST_ASSERT_TRUE(em->vertices == vm->vertices && em->kinematic_count == vm->kinematic_count &&
                     em->faces == vm->faces && em->edges == vm->edges &&
                     em->warp_edges == vm->warp_edges && em->weft_edges == vm->weft_edges &&
                     em->hinges == vm->hinges && em->warp_hinges == vm->warp_hinges);
    TEST_ASSERT_EQUAL_MEMORY(em->rest, vm->rest, n * sizeof em->rest[0]);
    TEST_ASSERT_EQUAL_MEMORY(em->inv_area, vm->inv_area, n * sizeof em->inv_area[0]);
    TEST_ASSERT_EQUAL_MEMORY(em->face, vm->face, (size_t)em->faces * sizeof em->face[0]);
    TEST_ASSERT_EQUAL_MEMORY(em->edge, vm->edge, (size_t)em->edges * sizeof em->edge[0]);
    TEST_ASSERT_EQUAL(em->hinge == NULL, vm->hinge == NULL);
    if (em->hinge) TEST_ASSERT_EQUAL_MEMORY(em->hinge, vm->hinge, (size_t)em->hinges * sizeof em->hinge[0]);
    TEST_ASSERT_EQUAL(em->tether == NULL, vm->tether == NULL);
    if (em->tether) TEST_ASSERT_EQUAL_MEMORY(em->tether, vm->tether, n * sizeof em->tether[0]);
    TEST_ASSERT_EQUAL_MEMORY(em->max_distance, vm->max_distance, n * sizeof(float));
    TEST_ASSERT_EQUAL_MEMORY(em->backstop, vm->backstop, n * sizeof em->backstop[0]);
    TEST_ASSERT_EQUAL_MEMORY(em->basis, vm->basis, n * sizeof em->basis[0]);
    for (size_t i = 0; i < n; ++i) {
        TEST_ASSERT_EQUAL_MEMORY(e->skin[i].bone, v->skin[i].bone, sizeof e->skin[i].bone);
        TEST_ASSERT_EQUAL_MEMORY(e->skin[i].weight, v->skin[i].weight, sizeof e->skin[i].weight);
    }
    TEST_ASSERT_EQUAL_MEMORY(e->direction, v->direction, n * sizeof e->direction[0]);
    TEST_ASSERT_EQUAL(e->corrective == NULL, v->corrective == NULL);
    if (e->corrective)
        TEST_ASSERT_EQUAL_MEMORY(e->corrective, v->corrective, (size_t)expected_set.corrective_count * n * sizeof *e->corrective);
    TEST_ASSERT_EQUAL_MEMORY(&e->material, &v->material, sizeof e->material);
    TEST_ASSERT_EQUAL_MEMORY(&e->linear_inertia, &v->linear_inertia, sizeof(float));
    TEST_ASSERT_EQUAL_MEMORY(&e->angular_inertia, &v->angular_inertia, sizeof(float));
}

static void same_outfit(const GarmentSet *e, const GarmentSet *v) {
    TEST_ASSERT_EQUAL_INT(e->bone_count, v->bone_count);
    for (int i = 0; i < e->bone_count; ++i) {
        TEST_ASSERT_EQUAL_STRING(e->bone_names[i], v->bone_names[i]);
        TEST_ASSERT_EQUAL_MEMORY(&e->inverse_binds[i], &v->inverse_binds[i], sizeof e->inverse_binds[i]);
    }
    TEST_ASSERT_EQUAL_INT(e->sphere_count, v->sphere_count);
    for (int i = 0; i < e->sphere_count; ++i) {
        TEST_ASSERT_EQUAL_UINT16(e->spheres[i].bone, v->spheres[i].bone);
        TEST_ASSERT_EQUAL_MEMORY(e->spheres[i].center, v->spheres[i].center, 4 * sizeof(float));
    }
    TEST_ASSERT_EQUAL_INT(e->cone_count, v->cone_count);
    TEST_ASSERT_EQUAL_MEMORY(e->cones, v->cones, (size_t)e->cone_count * sizeof e->cones[0]);
    TEST_ASSERT_EQUAL_INT(e->corrective_count, v->corrective_count);
    for (int i = 0; i < e->corrective_count; ++i) {
        TEST_ASSERT_EQUAL_STRING(e->corrective_names[i], v->corrective_names[i]);
        TEST_ASSERT_EQUAL_INT(i, garment_set_corrective(v, e->corrective_names[i]));
    }
}

/* shift 4 leaves the blob only 4-byte aligned, the least the format promises to work with. */
static void check_view(size_t shift) {
    static GarmentView view;
    uint32_t size = 0;
    uint8_t *data = read_file(GARMENT_FIXTURE_BLOB, &size, shift);
    const GarmentSet *set = garment_view(data + shift, size, &view);
    TEST_ASSERT_NOT_NULL(set);
    TEST_ASSERT_EQUAL_STRING(expected_set.id, set->id);
    TEST_ASSERT_EQUAL_INT(expected_set.piece_count, set->piece_count);
    same_outfit(&expected_set, set);
    for (int p = 0; p < set->piece_count; ++p) {
        same_piece(&expected_set.pieces[p], &set->pieces[p]);
        /* A view, not a copy: per-vertex arrays stay in the blob. */
        const uint8_t *rest = (const uint8_t *)set->pieces[p].mesh->rest;
        TEST_ASSERT_TRUE(rest >= data + shift && rest < data + shift + size);
    }
    free(data);
}

static void test_view_reads_every_field_the_writer_wrote(void) {
    check_view(0);
}

static void test_view_needs_only_four_byte_alignment(void) {
    check_view(4);
}

static void test_outfit_without_cloth_views_as_null(void) {
    static GarmentView view;
    uint32_t size = 0;
    uint8_t *data = read_file(GARMENT_FIXTURE_EMPTY, &size, 0);
    const GarmentSet *set = garment_view(data, size, &view);
    TEST_ASSERT_NULL(set);
    free(data);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_view_reads_every_field_the_writer_wrote);
    RUN_TEST(test_view_needs_only_four_byte_alignment);
    RUN_TEST(test_outfit_without_cloth_views_as_null);
    return UNITY_END();
}
