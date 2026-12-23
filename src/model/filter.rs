use std::collections::{BTreeMap, BTreeSet};

use sea_orm::{
    sea_query::{Expr, LikeExpr},
    Condition,
};

use crate::catalog::query::{
    AspectRatio, FilterLogic, FilterPredicate, FilterRule, IntMatch, LogicOperator, StringMatch,
    WallpaperOrientation,
};

use super::entities::item;

pub fn build_grouped_condition<'a, F, GFn, CFn>(
    filters: impl IntoIterator<Item = &'a F>,
    group_of: GFn,
    to_condition: CFn,
    logics: &[FilterLogic],
) -> Option<Condition>
where
    F: 'a,
    GFn: Fn(&F) -> i32,
    CFn: Fn(&F) -> Option<Condition>,
{
    let mut buckets: BTreeMap<i32, Vec<Condition>> = BTreeMap::new();
    for filter in filters {
        if let Some(condition) = to_condition(filter) {
            buckets.entry(group_of(filter)).or_default().push(condition);
        }
    }
    if buckets.is_empty() {
        return None;
    }

    let group_cond = |group: i32| -> Option<Condition> {
        buckets.get(&group).map(|conditions| {
            let mut out = Condition::all();
            for condition in conditions {
                out = out.add(condition.clone());
            }
            out
        })
    };

    let mut pair_conds = Vec::new();
    let mut referenced = BTreeSet::<i32>::new();
    for logic in logics {
        let a = group_cond(logic.group_a);
        let b = group_cond(logic.group_b);
        let (a, b) = match (a, b) {
            (Some(a), Some(b)) => (a, b),
            _ => continue,
        };
        let combined = match logic.operator {
            LogicOperator::Or => Condition::any().add(a).add(b),
            LogicOperator::And => Condition::all().add(a).add(b),
        };
        pair_conds.push(combined);
        referenced.insert(logic.group_a);
        referenced.insert(logic.group_b);
    }

    let mut outer = Condition::all();
    for pair in pair_conds {
        outer = outer.add(pair);
    }
    for group in buckets.keys() {
        if !referenced.contains(group) {
            if let Some(condition) = group_cond(*group) {
                outer = outer.add(condition);
            }
        }
    }
    Some(outer)
}

pub fn wallpaper_filters_to_condition(
    filters: &[FilterRule],
    logics: &[FilterLogic],
) -> Option<Condition> {
    build_grouped_condition(
        filters,
        |filter| filter.group,
        wallpaper_filter_to_condition,
        logics,
    )
}

pub fn wallpaper_query_to_condition(
    filters: &[FilterRule],
    logics: &[FilterLogic],
    search_text: &str,
) -> Option<Condition> {
    match (
        wallpaper_filters_to_condition(filters, logics),
        wallpaper_search_to_condition(search_text),
    ) {
        (Some(filters), Some(search)) => Some(Condition::all().add(filters).add(search)),
        (Some(filters), None) => Some(filters),
        (None, Some(search)) => Some(search),
        (None, None) => None,
    }
}

fn wallpaper_search_to_condition(search_text: &str) -> Option<Condition> {
    let search_text = search_text.trim();
    if search_text.is_empty() {
        return None;
    }

    let text = text_contains_condition(search_text)?;
    let pattern = literal_contains_pattern(search_text);
    let external_id = Expr::col((item::Entity, item::Column::ExternalId))
        .like(LikeExpr::new(pattern).escape('\\'));
    Some(Condition::any().add(text).add(external_id))
}

pub fn wallpaper_filter_to_condition(filter: &FilterRule) -> Option<Condition> {
    match &filter.predicate {
        FilterPredicate::Name { value, condition } => {
            name_condition_to_condition(value, *condition)
        }
        FilterPredicate::WallpaperType { value, condition } => string_condition_to_condition(
            || Expr::col((item::Entity, item::Column::Ty)),
            *condition,
            &value.to_ascii_lowercase(),
            false,
        ),
        FilterPredicate::Library { value, exclude } => Some(Condition::all().add(if *exclude {
            Expr::col((item::Entity, item::Column::LibraryId)).ne(*value)
        } else {
            Expr::col((item::Entity, item::Column::LibraryId)).eq(*value)
        })),
        FilterPredicate::Width { value, condition } => int_condition_to_condition(
            || Expr::col((item::Entity, item::Column::Width)),
            *condition,
            *value,
        ),
        FilterPredicate::Height { value, condition } => int_condition_to_condition(
            || Expr::col((item::Entity, item::Column::Height)),
            *condition,
            *value,
        ),
        FilterPredicate::Orientation { value, exclude } => {
            Some(orientation_condition(*value, *exclude))
        }
        FilterPredicate::AspectRatio { value, condition } => {
            Some(aspect_ratio_condition(*value, *condition))
        }
        FilterPredicate::Size { value, condition } => int_condition_to_condition(
            || Expr::col((item::Entity, item::Column::Size)),
            *condition,
            *value,
        ),
        FilterPredicate::ContentRating { value, condition } => string_condition_to_condition(
            || Expr::col((item::Entity, item::Column::ContentRating)),
            *condition,
            value,
            true,
        ),
        FilterPredicate::Tags { values, condition } => {
            tag_list_condition_to_condition(values, *condition)
        }
    }
}

fn known_dimensions() -> Condition {
    let width = Expr::col((item::Entity, item::Column::Width));
    let height = Expr::col((item::Entity, item::Column::Height));
    // Explicit NULL checks keep the negation true for missing dimensions.
    Condition::all()
        .add(width.clone().is_not_null())
        .add(height.clone().is_not_null())
        .add(width.gt(0))
        .add(height.gt(0))
}

fn orientation_condition(value: WallpaperOrientation, exclude: bool) -> Condition {
    let width = Expr::col((item::Entity, item::Column::Width));
    let height = Expr::col((item::Entity, item::Column::Height));
    let known = known_dimensions();
    let matches = match value {
        WallpaperOrientation::Landscape => width.gt(height),
        WallpaperOrientation::Portrait => width.lt(height),
        WallpaperOrientation::Square => width.eq(height),
        WallpaperOrientation::Unknown => return if exclude { known } else { known.not() },
    };
    known.add(if exclude { matches.not() } else { matches })
}

fn aspect_ratio_condition(value: AspectRatio, condition: IntMatch) -> Condition {
    let width = Expr::col((item::Entity, item::Column::Width));
    let height = Expr::col((item::Entity, item::Column::Height));
    let target_width = i64::from(value.width.get());
    let target_height = i64::from(value.height.get());
    let difference = Expr::expr(
        width
            .mul(target_height)
            .sub(height.clone().mul(target_width)),
    );

    // Each i32 × u32 cross product fits in i64. Split the coefficient to compute
    // floor(3% of height × target_width) without overflow or floating-point rounding.
    let scaled = 3 * target_width;
    let upper = height
        .clone()
        .mul(scaled / 100)
        .add(height.mul(scaled % 100).div(100));
    let lower = upper.clone().mul(-1);
    known_dimensions().add(match condition {
        IntMatch::Equal => difference.between(lower, upper),
        IntMatch::NotEqual => difference.not_between(lower, upper),
        IntMatch::Less => difference.lt(lower),
        IntMatch::LessEqual => difference.lte(upper),
        IntMatch::Greater => difference.gt(upper),
        IntMatch::GreaterEqual => difference.gte(lower),
    })
}

/// Tag-set membership. IS → has any of `values`; IS_NOT → has none of
/// them. Empty list imposes no constraint.
fn tag_list_condition_to_condition(values: &[String], cond: StringMatch) -> Option<Condition> {
    let names: Vec<&String> = values.iter().filter(|v| !v.is_empty()).collect();
    if names.is_empty() {
        return None;
    }
    let exists = |tag: &str| {
        format!(
            "EXISTS (SELECT 1 FROM item_tag JOIN tag ON tag.id = item_tag.tag_id \
             WHERE item_tag.item_id = item.id AND tag.name = {} COLLATE NOCASE)",
            sqlite_quote(tag)
        )
    };
    match cond {
        StringMatch::Is | StringMatch::Contains => {
            let mut any = Condition::any();
            for tag in names {
                any = any.add(Expr::cust(exists(tag)));
            }
            Some(any)
        }
        StringMatch::IsNot | StringMatch::ContainsNot => {
            let mut all = Condition::all();
            for tag in names {
                all = all.add(Expr::cust(format!("NOT {}", exists(tag))));
            }
            Some(all)
        }
    }
}

fn name_condition_to_condition(value: &str, cond: StringMatch) -> Option<Condition> {
    match cond {
        StringMatch::Contains => text_contains_condition(value),
        StringMatch::ContainsNot => {
            let fts_query = build_fts_match_query(value)?;
            let quoted = sqlite_quote(&fts_query);
            let esc = value.replace('\'', "''");
            let tag_exists = format!(
                "EXISTS (SELECT 1 FROM item_tag JOIN tag ON tag.id = item_tag.tag_id \
                 WHERE item_tag.item_id = item.id AND tag.name LIKE '%{esc}%' COLLATE NOCASE)"
            );
            let fts = format!(
                "item.id NOT IN (SELECT rowid FROM item_fts WHERE item_fts MATCH {quoted})"
            );
            Some(
                Condition::all()
                    .add(Expr::cust(fts))
                    .add(Expr::cust(format!("NOT {tag_exists}"))),
            )
        }
        _ => string_condition_to_condition(
            || Expr::col((item::Entity, item::Column::DisplayName)),
            cond,
            value,
            false,
        ),
    }
}

fn text_contains_condition(value: &str) -> Option<Condition> {
    let fts_query = build_fts_match_query(value)?;
    let quoted = sqlite_quote(&fts_query);
    let esc = value.replace('\'', "''");
    let fts = format!("item.id IN (SELECT rowid FROM item_fts WHERE item_fts MATCH {quoted})");
    let tag_exists = format!(
        "EXISTS (SELECT 1 FROM item_tag JOIN tag ON tag.id = item_tag.tag_id \
         WHERE item_tag.item_id = item.id AND tag.name LIKE '%{esc}%' COLLATE NOCASE)"
    );
    Some(
        Condition::any()
            .add(Expr::cust(fts))
            .add(Expr::cust(tag_exists)),
    )
}

fn literal_contains_pattern(value: &str) -> String {
    let mut escaped = String::with_capacity(value.len() + 2);
    escaped.push('%');
    for ch in value.chars() {
        if matches!(ch, '\\' | '%' | '_') {
            escaped.push('\\');
        }
        escaped.push(ch);
    }
    escaped.push('%');
    escaped
}

fn build_fts_match_query(input: &str) -> Option<String> {
    let terms: Vec<String> = input
        .split_whitespace()
        .map(str::trim)
        .filter(|term| !term.is_empty())
        .map(|term| format!("\"{}\"*", term.replace('"', "\"\"")))
        .collect();
    if terms.is_empty() {
        None
    } else {
        Some(terms.join(" AND "))
    }
}

fn sqlite_quote(input: &str) -> String {
    format!("'{}'", input.replace('\'', "''"))
}

fn string_condition_to_condition<E>(
    col: E,
    cond: StringMatch,
    value: &str,
    null_matches_negative: bool,
) -> Option<Condition>
where
    E: Fn() -> sea_orm::sea_query::Expr,
{
    match cond {
        StringMatch::Contains => Some(Condition::all().add(col().like(format!("%{value}%")))),
        StringMatch::ContainsNot => {
            let not_like = col().not_like(format!("%{value}%"));
            if null_matches_negative {
                Some(Condition::any().add(col().is_null()).add(not_like))
            } else {
                Some(Condition::all().add(not_like))
            }
        }
        StringMatch::Is => Some(Condition::all().add(col().eq(value))),
        StringMatch::IsNot => {
            let ne = col().ne(value);
            if null_matches_negative {
                Some(Condition::any().add(col().is_null()).add(ne))
            } else {
                Some(Condition::all().add(ne))
            }
        }
    }
}

fn int_condition_to_condition<E>(col: E, cond: IntMatch, value: i64) -> Option<Condition>
where
    E: Fn() -> sea_orm::sea_query::Expr,
{
    let expr = match cond {
        IntMatch::Equal => col().eq(value),
        IntMatch::NotEqual => col().ne(value),
        IntMatch::Less => col().lt(value),
        IntMatch::LessEqual => col().lte(value),
        IntMatch::Greater => col().gt(value),
        IntMatch::GreaterEqual => col().gte(value),
    };
    Some(Condition::all().add(expr))
}

#[cfg(test)]
mod tests {
    use sea_orm::{DatabaseConnection, EntityTrait, QueryFilter, QueryOrder, Set};

    use super::*;
    use crate::model::{
        connect_url,
        entities::{item, library},
        repo::{self, ItemUpsertArgs},
    };

    async fn seed() -> sea_orm::DatabaseConnection {
        let db = connect_url("sqlite::memory:").await.unwrap();
        let plugin = repo::upsert_plugin(&db, "p", "1").await.unwrap();
        let lib_a = repo::add_library(&db, plugin.id, "/lib/a").await.unwrap();
        let lib_b = repo::add_library(&db, plugin.id, "/lib/b").await.unwrap();

        repo::upsert_item(
            &db,
            ItemUpsertArgs {
                plugin_id: plugin.id,
                library_id: lib_a.id,
                path: "city.png",
                ty: "image",
                sub_type: "",
                display_name: "City",
                preview_path: None,
                description: Some("sunset skyline"),
                external_id: Some("wallhaven-Ab_C%42"),
                web_url: None,
                update_available: false,
                size: Some(2048),
                width: Some(1920),
                height: Some(1080),
                content_rating: Some("Everyone"),
                can_remove: None,
            },
        )
        .await
        .unwrap();
        repo::upsert_item(
            &db,
            ItemUpsertArgs {
                plugin_id: plugin.id,
                library_id: lib_b.id,
                path: "portrait.webm",
                ty: "video",
                sub_type: "",
                display_name: "Portrait",
                preview_path: None,
                description: None,
                external_id: Some("wallhaven-AbXCDY42"),
                web_url: None,
                update_available: false,
                size: Some(4096),
                width: Some(900),
                height: Some(1600),
                content_rating: Some("Mature"),
                can_remove: None,
            },
        )
        .await
        .unwrap();
        repo::upsert_item(
            &db,
            ItemUpsertArgs {
                plugin_id: plugin.id,
                library_id: lib_a.id,
                path: "unrated.png",
                ty: "image",
                sub_type: "",
                display_name: "Unrated",
                preview_path: None,
                description: None,
                external_id: None,
                web_url: None,
                update_available: false,
                size: Some(1024),
                width: Some(640),
                height: Some(480),
                content_rating: None,
                can_remove: None,
            },
        )
        .await
        .unwrap();
        db
    }

    async fn dimensions(rows: &[(&str, Option<i32>, Option<i32>)]) -> DatabaseConnection {
        let db = connect_url("sqlite::memory:").await.unwrap();
        let plugin = repo::upsert_plugin(&db, "p", "1").await.unwrap();
        let library = repo::add_library(&db, plugin.id, "/lib").await.unwrap();
        item::Entity::insert_many(rows.iter().map(|&(name, width, height)| item::ActiveModel {
            plugin_id: Set(plugin.id),
            library_id: Set(library.id),
            path: Set(name.to_owned()),
            display_name: Set(name.to_owned()),
            ty: Set("image".to_owned()),
            width: Set(width),
            height: Set(height),
            added_at: Set(0),
            seen_scan_id: Set(0),
            ..Default::default()
        }))
        .exec(&db)
        .await
        .unwrap();
        db
    }

    async fn matching(db: &DatabaseConnection, predicate: FilterPredicate) -> Vec<String> {
        let rule = FilterRule {
            group: 0,
            predicate,
        };
        item::Entity::find()
            .filter(wallpaper_filter_to_condition(&rule).unwrap())
            .order_by_asc(item::Column::Path)
            .all(db)
            .await
            .unwrap()
            .into_iter()
            .map(|row| row.path)
            .collect()
    }

    #[tokio::test]
    async fn wallpaper_ratio_orientation_requires_known_dimensions() {
        use WallpaperOrientation::*;
        let db = dimensions(&[
            ("wide", Some(101), Some(100)),
            ("tall", Some(99), Some(100)),
            ("square", Some(100), Some(100)),
            ("missing-width", None, Some(100)),
            ("missing-height", Some(100), None),
            ("zero", Some(0), Some(100)),
            ("negative", Some(100), Some(-1)),
        ])
        .await;
        let orient =
            |value, exclude| matching(&db, FilterPredicate::Orientation { value, exclude });
        assert_eq!(orient(Landscape, false).await, ["wide"]);
        assert_eq!(orient(Portrait, false).await, ["tall"]);
        assert_eq!(orient(Square, false).await, ["square"]);
        assert_eq!(orient(Landscape, true).await, ["square", "tall"]);
        assert_eq!(orient(Unknown, true).await, ["square", "tall", "wide"]);
        assert_eq!(
            orient(Unknown, false).await,
            ["missing-height", "missing-width", "negative", "zero"]
        );
    }

    #[tokio::test]
    async fn quick_orientation_keeps_unknown_independent_and_intersects_groups() {
        use WallpaperOrientation::*;
        let db = dimensions(&[
            ("a", Some(32), Some(18)),
            ("b", Some(18), Some(32)),
            ("c", Some(32), Some(32)),
            ("d", None, None),
            ("other", Some(32), Some(18)),
        ])
        .await;
        let orientations = [Landscape, Portrait, Square, Unknown];
        for mask in 0..16 {
            let mut settings = crate::settings::GlobalSettings::default();
            settings.wallpaper_skip_orientations = orientations
                .iter()
                .copied()
                .filter(|value| mask & (1 << (value.code() - 1)) != 0)
                .collect();
            let (mut filters, mut logics) = settings.wallpaper_queue_filter();
            let matches = |filters: &[FilterRule], logics: &[FilterLogic]| {
                let mut query = item::Entity::find();
                if let Some(condition) = wallpaper_filters_to_condition(filters, logics) {
                    query = query.filter(condition);
                }
                query.order_by_asc(item::Column::Path)
            };
            let names =
                |rows: Vec<item::Model>| rows.into_iter().map(|row| row.path).collect::<Vec<_>>();
            let mut expected: Vec<_> = ["a", "b", "c", "d", "other"]
                .into_iter()
                .zip([Landscape, Portrait, Square, Unknown, Landscape])
                .filter_map(|(name, value)| {
                    (!settings.wallpaper_skip_orientations.contains(&value)).then_some(name)
                })
                .collect();
            assert_eq!(
                names(matches(&filters, &logics).all(&db).await.unwrap()),
                expected
            );
            filters.clear();
            logics.clear();
            filters.push(FilterRule {
                group: 0,
                predicate: FilterPredicate::Name {
                    value: "other".into(),
                    condition: StringMatch::IsNot,
                },
            });
            WallpaperOrientation::apply_exclusions(
                &settings.wallpaper_skip_orientations,
                &mut filters,
                &mut logics,
            );
            expected.retain(|&name| name != "other");
            assert_eq!(
                names(matches(&filters, &logics).all(&db).await.unwrap()),
                expected
            );
        }
    }

    #[tokio::test]
    async fn wallpaper_ratio_comparisons_include_both_tolerance_boundaries() {
        use IntMatch::*;
        let db = dimensions(&[
            ("a", Some(193), Some(100)),
            ("b", Some(194), Some(100)),
            ("c", Some(200), Some(100)),
            ("d", Some(206), Some(100)),
            ("e", Some(207), Some(100)),
            ("missing", None, Some(100)),
            ("invalid", Some(100), Some(0)),
        ])
        .await;
        let compare = |condition| {
            matching(
                &db,
                FilterPredicate::AspectRatio {
                    value: AspectRatio::new(2, 1).unwrap(),
                    condition,
                },
            )
        };
        assert_eq!(compare(Equal).await, ["b", "c", "d"]);
        assert_eq!(compare(NotEqual).await, ["a", "e"]);
        assert_eq!(compare(Less).await, ["a"]);
        assert_eq!(compare(Greater).await, ["e"]);
        assert_eq!(compare(LessEqual).await, ["a", "b", "c", "d"]);
        assert_eq!(compare(GreaterEqual).await, ["b", "c", "d", "e"]);
    }

    #[tokio::test]
    async fn wallpaper_ratio_large_cross_products_remain_exact() {
        let db = dimensions(&[
            ("below", Some(1_939_999_999), Some(2_000_000_000)),
            ("square", Some(i32::MAX), Some(i32::MAX)),
            ("above", Some(2_060_000_001), Some(2_000_000_000)),
        ])
        .await;
        let compare = |w, h, condition| {
            matching(
                &db,
                FilterPredicate::AspectRatio {
                    value: AspectRatio::new(w, h).unwrap(),
                    condition,
                },
            )
        };
        // Each outlier misses its respective bound by one cross-product unit.
        assert_eq!(
            compare(3_879_999_999, 3_880_000_001, IntMatch::Less).await,
            ["below"]
        );
        assert_eq!(
            compare(4_120_000_003, 4_120_000_001, IntMatch::Greater).await,
            ["above"]
        );
        assert_eq!(
            compare(u32::MAX, u32::MAX, IntMatch::Equal).await,
            ["square"]
        );
    }

    #[tokio::test]
    async fn content_rating_exclusion_keeps_unrated_items() {
        let db = seed().await;
        let filter = FilterRule {
            group: 0,
            predicate: FilterPredicate::ContentRating {
                value: "Mature".into(),
                condition: StringMatch::IsNot,
            },
        };

        let condition = wallpaper_filters_to_condition(&[filter], &[]).unwrap();
        let rows = item::Entity::find()
            .filter(condition)
            .all(&db)
            .await
            .unwrap();
        let names: BTreeSet<_> = rows.into_iter().map(|row| row.display_name).collect();

        assert_eq!(
            names,
            BTreeSet::from(["City".to_owned(), "Unrated".to_owned()])
        );
    }

    #[tokio::test]
    async fn wallpaper_filters_to_condition_matches_grouped_rules() {
        let db = seed().await;

        let name = FilterRule {
            group: 0,
            predicate: FilterPredicate::Name {
                value: "City".into(),
                condition: StringMatch::Contains,
            },
        };

        let width = FilterRule {
            group: 0,
            predicate: FilterPredicate::Width {
                value: 1000,
                condition: IntMatch::GreaterEqual,
            },
        };

        let condition = wallpaper_filters_to_condition(&[name, width], &[]).unwrap();
        let rows = item::Entity::find()
            .find_also_related(library::Entity)
            .filter(condition)
            .all(&db)
            .await
            .unwrap();

        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].0.display_name, "City");
    }

    #[tokio::test]
    async fn wallpaper_filters_to_condition_honors_group_or_logic() {
        let db = seed().await;

        let ty = FilterRule {
            group: 0,
            predicate: FilterPredicate::WallpaperType {
                value: "video".into(),
                condition: StringMatch::Is,
            },
        };

        let wide = FilterRule {
            group: 1,
            predicate: FilterPredicate::Width {
                value: 1500,
                condition: IntMatch::GreaterEqual,
            },
        };

        let logic = FilterLogic {
            operator: LogicOperator::Or,
            group_a: 0,
            group_b: 1,
        };

        let condition = wallpaper_filters_to_condition(&[ty, wide], &[logic]).unwrap();
        let rows = item::Entity::find()
            .find_also_related(library::Entity)
            .filter(condition)
            .all(&db)
            .await
            .unwrap();

        assert_eq!(rows.len(), 2);
    }

    #[tokio::test]
    async fn wallpaper_name_contains_matches_description_via_fts() {
        let db = seed().await;

        let name = FilterRule {
            group: 0,
            predicate: FilterPredicate::Name {
                value: "skyline".into(),
                condition: StringMatch::Contains,
            },
        };

        let condition = wallpaper_filters_to_condition(&[name], &[]).unwrap();
        let rows = item::Entity::find()
            .find_also_related(library::Entity)
            .filter(condition)
            .all(&db)
            .await
            .unwrap();

        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].0.display_name, "City");
    }

    #[tokio::test]
    async fn wallpaper_search_matches_external_id_literal_substring() {
        let db = seed().await;

        let condition = wallpaper_query_to_condition(&[], &[], "B_C%4").unwrap();
        let rows = item::Entity::find()
            .find_also_related(library::Entity)
            .filter(condition)
            .all(&db)
            .await
            .unwrap();

        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].0.display_name, "City");
    }

    #[tokio::test]
    async fn wallpaper_search_ands_with_structured_filters() {
        let db = seed().await;
        let video = FilterRule {
            group: 0,
            predicate: FilterPredicate::WallpaperType {
                value: "video".into(),
                condition: StringMatch::Is,
            },
        };

        let condition = wallpaper_query_to_condition(&[video], &[], "B_C%4").unwrap();
        let rows = item::Entity::find()
            .find_also_related(library::Entity)
            .filter(condition)
            .all(&db)
            .await
            .unwrap();

        assert!(rows.is_empty());
    }

    #[tokio::test]
    async fn wallpaper_search_keeps_existing_text_matches() {
        let db = seed().await;

        let condition = wallpaper_query_to_condition(&[], &[], "skyline").unwrap();
        let rows = item::Entity::find()
            .find_also_related(library::Entity)
            .filter(condition)
            .all(&db)
            .await
            .unwrap();

        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].0.display_name, "City");
    }
}
