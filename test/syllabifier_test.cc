//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-07-05 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <filesystem>
#include <gtest/gtest.h>
#include <rime/dict/prism.h>
#include <rime/algo/algebra.h>
#include <rime/algo/syllabifier.h>

using namespace rime;

class RimeSyllabifierTest : public ::testing::Test {
 public:
  virtual void SetUp() {
    vector<string> syllables;
    syllables.push_back("a");      // 0 == id
    syllables.push_back("an");     // 1
    syllables.push_back("cha");    // 2
    syllables.push_back("chan");   // 3
    syllables.push_back("chang");  // 4
    syllables.push_back("gan");    // 5
    syllables.push_back("han");    // 6
    syllables.push_back("hang");   // 7
    syllables.push_back("na");     // 8
    syllables.push_back("tu");     // 9
    syllables.push_back("tuan");   // 10
    std::sort(syllables.begin(), syllables.end());
    for (size_t i = 0; i < syllables.size(); ++i) {
      syllable_id_[syllables[i]] = i;
    }

    path file_path("syllabifier_test.bin");
    prism_.reset(new Prism(file_path));
    set<string> keyset;
    std::copy(syllables.begin(), syllables.end(),
              std::inserter(keyset, keyset.begin()));
    prism_->Build(keyset);
  }

  virtual void TearDown() {}

 protected:
  map<string, SyllableId> syllable_id_;
  the<Prism> prism_;
};

TEST_F(RimeSyllabifierTest, CaseAlpha) {
  Syllabifier s;
  SyllableGraph g;
  const string input("a");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(1));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][1]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

TEST_F(RimeSyllabifierTest, CaseFailure) {
  Syllabifier s;
  SyllableGraph g;
  const string input("ang");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length() - 1, g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_TRUE(g.vertices.end() == g.vertices.find(1));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(2));
  EXPECT_EQ(kNormalSpelling, g.vertices[2]);
  SpellingMap& sp(g.edges[0][2]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["an"]));
}

TEST_F(RimeSyllabifierTest, CaseChangan) {
  Syllabifier s;
  SyllableGraph g;
  const string input("changan");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(4, g.vertices.size());
  // not c'han'gan or c'hang'an
  EXPECT_TRUE(g.vertices.end() == g.vertices.find(1));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(4));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(5));
  EXPECT_EQ(kNormalSpelling, g.vertices[4]);
  EXPECT_EQ(kNormalSpelling, g.vertices[5]);
  // chan, chang but not cha
  EndVertexMap& e0(g.edges[0]);
  EXPECT_EQ(2, e0.size());
  ASSERT_FALSE(e0.end() == e0.find(4));
  ASSERT_FALSE(e0.end() == e0.find(5));
  EXPECT_FALSE(e0[4].end() == e0[4].find(syllable_id_["chan"]));
  EXPECT_FALSE(e0[5].end() == e0[5].find(syllable_id_["chang"]));
  // gan$
  EndVertexMap& e4(g.edges[4]);
  EXPECT_EQ(1, e4.size());
  ASSERT_FALSE(e4.end() == e4.find(7));
  EXPECT_FALSE(e4[7].end() == e4[7].find(syllable_id_["gan"]));
  // an$
  EndVertexMap& e5(g.edges[5]);
  EXPECT_EQ(1, e5.size());
  ASSERT_FALSE(e5.end() == e5.find(7));
  EXPECT_FALSE(e5[7].end() == e5[7].find(syllable_id_["an"]));
}

TEST_F(RimeSyllabifierTest, CaseTuan) {
  Syllabifier s;
  SyllableGraph g;
  const string input("tuan");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(3, g.vertices.size());
  // both tu'an and tuan
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(2));
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(4));
  EXPECT_EQ(kAmbiguousSpelling, g.vertices[2]);
  EXPECT_EQ(kNormalSpelling, g.vertices[4]);
  EndVertexMap& e0(g.edges[0]);
  EXPECT_EQ(2, e0.size());
  ASSERT_FALSE(e0.end() == e0.find(2));
  ASSERT_FALSE(e0.end() == e0.find(4));
  EXPECT_FALSE(e0[2].end() == e0[2].find(syllable_id_["tu"]));
  EXPECT_FALSE(e0[4].end() == e0[4].find(syllable_id_["tuan"]));
  // an$
  EndVertexMap& e2(g.edges[2]);
  EXPECT_EQ(1, e2.size());
  ASSERT_FALSE(e2.end() == e2.find(4));
  EXPECT_FALSE(e2[4].end() == e2[4].find(syllable_id_["an"]));
}

TEST_F(RimeSyllabifierTest, CaseChainingAmbiguity) {
  Syllabifier s;
  SyllableGraph g;
  const string input("anana");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(input.length() + 1, g.vertices.size());
}

TEST_F(RimeSyllabifierTest, TransposedSyllableGraph) {
  Syllabifier s;
  SyllableGraph g;
  const string input("changan");
  s.BuildSyllableGraph(input, *prism_, &g);
  ASSERT_FALSE(g.indices.end() == g.indices.find(0));
  EXPECT_EQ(2, g.indices[0].size());
  EXPECT_FALSE(g.indices[0].end() == g.indices[0].find(syllable_id_["chan"]));
  EXPECT_FALSE(g.indices[0].end() == g.indices[0].find(syllable_id_["chang"]));
  ASSERT_EQ(1, g.indices[0][syllable_id_["chan"]].size());
  ASSERT_FALSE(NULL == g.indices[0][syllable_id_["chan"]][0]);
  EXPECT_EQ(4, g.indices[0][syllable_id_["chan"]][0]->end_pos);
}

TEST_F(RimeSyllabifierTest, TrimLeadingDelimiters) {
  Syllabifier s(" '");
  SyllableGraph g;
  const string input("''a");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(3));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][3]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

TEST_F(RimeSyllabifierTest, TrimTrailingDelimiters) {
  Syllabifier s(" '");
  SyllableGraph g;
  const string input("a''");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(3));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][3]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

TEST_F(RimeSyllabifierTest, TrimBothLeadingAndTrailingDelimiters) {
  Syllabifier s(" '");
  SyllableGraph g;
  const string input("''a''");
  s.BuildSyllableGraph(input, *prism_, &g);
  EXPECT_EQ(input.length(), g.input_length);
  EXPECT_EQ(input.length(), g.interpreted_length);
  EXPECT_EQ(2, g.vertices.size());
  ASSERT_FALSE(g.vertices.end() == g.vertices.find(5));
  EXPECT_EQ(kNormalSpelling, g.vertices[1]);
  SpellingMap& sp(g.edges[0][5]);
  EXPECT_EQ(1, sp.size());
  ASSERT_FALSE(sp.end() == sp.find(syllable_id_["a"]));
  EXPECT_EQ(kNormalSpelling, sp[0].type);
  EXPECT_EQ(0.0, sp[0].credibility);
}

// IsNormalPinyinPrefix 是容错闸门的"输入是否合法全拼"判据（二遍质量门、
// 首遍纠错放行、词首删除边都看它）。分隔符不消耗语音，可达性必须传过去，
// 与 BuildSyllableGraph 同口径——2026-12-09 前在分隔符处断了可达性，
// 两个以上分隔符的整串被判成非法，首遍灌进几百个纠错候选。
TEST_F(RimeSyllabifierTest, NormalPrefixAcrossDelimiters) {
  Syllabifier s("'");
  // 以下每条旧实现都判 false：尾部 trie 从旧节点走到死路
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang'an'na", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chan'gan'na", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang'gan'han'na", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("'chang'an", *prism_));
}

TEST_F(RimeSyllabifierTest, NormalPrefixDelimiterEdges) {
  Syllabifier s("'");
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang'an", *prism_));    // 单分隔符
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang''an", *prism_));   // 连续分隔符
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang'an'", *prism_));   // 尾随分隔符
  // 末音节打了一半：仍是合法前缀（单字母音节只许在末尾补全位）
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chan'gan'a", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chan'gan'g", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang'an'n", *prism_));
  // 段间单字母音节是完整音节：尾部游标必须跨分隔符重置（2026-12-10 复审：
  // 原实现从 'a' 的节点继续走 'han'，"ah" 死路误判非法前缀）
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chan'a'han", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chan'a'gan", *prism_));
}

TEST_F(RimeSyllabifierTest, NormalPrefixRejectsBrokenInput) {
  Syllabifier s("'");
  EXPECT_FALSE(s.IsNormalPinyinPrefix("xan", *prism_));
  EXPECT_FALSE(s.IsNormalPinyinPrefix("chan'x", *prism_));
  EXPECT_FALSE(s.IsNormalPinyinPrefix("chan'ga'x", *prism_));
  EXPECT_FALSE(s.IsNormalPinyinPrefix("chang'a'x", *prism_));
  // 无分隔符时单字母夹在中间不算完整音节（womn 防误判）
  EXPECT_FALSE(s.IsNormalPinyinPrefix("ahan", *prism_));
}

// 不带分隔符的输入走原路径，判据一字不变。
TEST_F(RimeSyllabifierTest, NormalPrefixWithoutDelimiterUnchanged) {
  Syllabifier s("'");
  EXPECT_TRUE(s.IsNormalPinyinPrefix("", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("changan", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("chang", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("tuan", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("anhan", *prism_));
  EXPECT_TRUE(s.IsNormalPinyinPrefix("hana", *prism_));      // 尾部单字母
  EXPECT_TRUE(s.IsNormalPinyinPrefix("changg", *prism_));    // 还在打字
  EXPECT_FALSE(s.IsNormalPinyinPrefix("chx", *prism_));
  EXPECT_FALSE(s.IsNormalPinyinPrefix("hangz", *prism_));
  EXPECT_FALSE(s.IsNormalPinyinPrefix("nahangx", *prism_));
}

// 纠错边统计：图上带 is_correction 的拼写数。
static size_t CountCorrectionEdges(const SyllableGraph& g) {
  size_t n = 0;
  for (const auto& from : g.edges) {
    for (const auto& to : from.second) {
      for (const auto& sp : to.second) {
        if (sp.second.is_correction)
          ++n;
      }
    }
  }
  return n;
}

// 开满四条纠错边（与产品同款 credibility，窗口 4）的切分器。
static Syllabifier CorrectionalSyllabifier() {
  Syllabifier s("'");
  s.SetCorrectionScanWindow(4);
  s.EnableTranspose(-8);
  s.EnableDeletion(-8);
  s.EnableSubstitution(-8);
  s.EnableInsertion(-8);
  return s;
}

// 2026-12-09（洗脑式案）：用户用分隔符亲手隔开、且本身读得通的音节照字面
// 走，不生成任何纠错边。xi'an'shi 的 an 被换位边读成 na，两字母简拼再展开
// 出 nao，词库现成的"洗脑式"排到第 2；分隔符是用户打的音节边界，引擎不该
// 再替用户猜。
TEST_F(RimeSyllabifierTest, NoCorrectionEdgesInLiteralDelimitedSegments) {
  Syllabifier s = CorrectionalSyllabifier();
  SyllableGraph g;
  s.BuildSyllableGraph("chan'gan", *prism_, &g);
  EXPECT_EQ(g.input_length, g.interpreted_length);
  // 正常切分仍在：chan/chang + gan
  ASSERT_NE(g.edges[0].find(5), g.edges[0].end());
  ASSERT_NE(g.edges.find(5), g.edges.end());
  ASSERT_NE(g.edges[5].find(8), g.edges[5].end());
  EXPECT_EQ(0u, CountCorrectionEdges(g));
}

// 段读不通（真打错了）照旧纠错：删除边把 hhan 救成 han。
TEST_F(RimeSyllabifierTest, CorrectionEdgesSurviveInBrokenDelimitedSegment) {
  Syllabifier s = CorrectionalSyllabifier();
  SyllableGraph g;
  s.BuildSyllableGraph("hhan'gan", *prism_, &g);
  EXPECT_GT(CountCorrectionEdges(g), 0u);
  // 右段 gan 读得通：它的位置上不许有纠错边。先钉住 gan 的正常边存在，
  // 防止"右段整体无边"的回归从这里空过。
  ASSERT_NE(g.edges.find(5), g.edges.end());
  ASSERT_NE(g.edges[5].find(8), g.edges[5].end());
  for (const auto& from : g.edges) {
    if (from.first < 5) {
      continue;
    }
    for (const auto& to : from.second) {
      for (const auto& sp : to.second) {
        EXPECT_FALSE(sp.second.is_correction) << "edge [" << from.first << ","
                                              << to.first << ")";
      }
    }
  }
}

// 镜像方向固化（2026-12-10 复审 C1）：换位错字 + 亲手分隔符也照字面——
// "tu'na" 里 na 本身读得通，tu↔an 的换位救援被字面段规则抑制是设计意图
// （用户隔开的就是 na；未加分隔符的 "tuna" 照旧纠错）。
TEST_F(RimeSyllabifierTest, LiteralSegmentsSuppressTransposeRescue) {
  Syllabifier s = CorrectionalSyllabifier();
  SyllableGraph g;
  s.BuildSyllableGraph("tu'na", *prism_, &g);
  EXPECT_EQ(0u, CountCorrectionEdges(g));
  // 正常读法仍在：tu + na
  ASSERT_FALSE(g.edges[0].end() == g.edges[0].find(3));
  ASSERT_NE(g.edges[3].find(5), g.edges[3].end());
  // 被抑制的换位读法 an 不出现在任何边上
  for (const auto& from : g.edges) {
    for (const auto& to : from.second) {
      EXPECT_EQ(to.second.find(syllable_id_["an"]), to.second.end())
          << "edge [" << from.first << "," << to.first << ")";
    }
  }
}

// 不加分隔符的输入容错完全不变：chan 的删除边照常生成。
TEST_F(RimeSyllabifierTest, UndelimitedInputKeepsCorrectionEdges) {
  Syllabifier s = CorrectionalSyllabifier();
  SyllableGraph g;
  s.BuildSyllableGraph("chan", *prism_, &g);
  EXPECT_GT(CountCorrectionEdges(g), 0u);
}

class CanonicalizeSyllabifierTest : public ::testing::Test {
 protected:
  void SetUp() override {
    test_prism_path_ =
        std::filesystem::temp_directory_path() / "test_canonicalize.prism.bin";

    // 宮保拼音並擊碼
    Syllabary syllabary = {
        "ZF",     // zhi
        "ZFUR",   // zhui
        "ZFURO",  // zhong
        "SA",     // sa
        "HE",     // he
        "GE",     // ge
        "HGE"     // re
    };

    Prism prism(test_prism_path_);
    ASSERT_TRUE(prism.Build(syllabary));
    ASSERT_TRUE(prism.Save());

    loaded_prism_ = std::make_unique<Prism>(test_prism_path_);
    ASSERT_TRUE(loaded_prism_->Load());

    auto rules = New<ConfigList>();
    // 宮保拼音 3.0 標準鍵序
    rules->Append(New<ConfigValue>("reorder SCZHLFGDBKTPIUÜANREO"));
    canonicalizer_ = std::make_unique<Projection>();
    ASSERT_TRUE(canonicalizer_->Load(rules));
  }

  void TearDown() override {
    loaded_prism_.reset();
    if (std::filesystem::exists(test_prism_path_)) {
      std::filesystem::remove(test_prism_path_);
    }
  }

  std::filesystem::path test_prism_path_;
  std::unique_ptr<Prism> loaded_prism_;
  std::unique_ptr<Projection> canonicalizer_;
};

// 測試 1: 基礎聲母同手倒錯 (FZ -> ZF) 與多鍵倒錯 (FZURO -> ZFURO)
TEST_F(CanonicalizeSyllabifierTest, BasicInversion) {
  Syllabifier syllabifier("'", false, false, canonicalizer_.get());
  SyllableGraph graph;

  // 輸入亂序碼 FZURO (意圖打 zhong)，標準碼為 ZFURO
  int farthest =
      syllabifier.BuildSyllableGraph("FZURO", *loaded_prism_, &graph);

  EXPECT_EQ(5, farthest);
  EXPECT_EQ(5, graph.interpreted_length);

  // 驗證圖上是否存在從起點 0 到終點 5 的邊
  ASSERT_NE(graph.edges.find(0), graph.edges.end());
  auto& end_vertices = graph.edges[0];
  ASSERT_NE(end_vertices.find(5), end_vertices.end());

  // 取得該邊匹配到的音節 ID，確認對應 Prism 內的 "ZFURO"
  int expected_syll_id = -1;
  ASSERT_TRUE(loaded_prism_->GetValue("ZFURO", &expected_syll_id));
  EXPECT_NE(end_vertices[5].find(expected_syll_id), end_vertices[5].end());
}

// 測試 2: 雙手交錯落鍵 (UZRF -> ZFUR)
TEST_F(CanonicalizeSyllabifierTest, CrossHandInterleaving) {
  Syllabifier syllabifier("'", false, false, canonicalizer_.get());
  SyllableGraph graph;

  // 右手 U/R 與左手 Z/F 交錯落鍵: U-Z-R-F
  int farthest = syllabifier.BuildSyllableGraph("UZRF", *loaded_prism_, &graph);

  EXPECT_EQ(4, farthest);
  int expected_syll_id = -1;
  ASSERT_TRUE(loaded_prism_->GetValue("ZFUR", &expected_syll_id));

  ASSERT_NE(graph.edges[0].find(4), graph.edges[0].end());
  EXPECT_NE(graph.edges[0][4].find(expected_syll_id), graph.edges[0][4].end());
}

// 測試 3: 連續多音節串流切分 (FZURO'SA 與無分隔符 FZUROSA)
TEST_F(CanonicalizeSyllabifierTest, MultiSyllableStreaming) {
  Syllabifier syllabifier("'", false, false, canonicalizer_.get());

  int id_zfuro = -1;
  int id_sa = -1;
  ASSERT_TRUE(loaded_prism_->GetValue("ZFURO", &id_zfuro));
  ASSERT_TRUE(loaded_prism_->GetValue("SA", &id_sa));

  // 情況 A: 帶隔音符號 FZURO'SA
  {
    SyllableGraph graph;
    int farthest =
        syllabifier.BuildSyllableGraph("FZURO'SA", *loaded_prism_, &graph);
    EXPECT_EQ(8, farthest);

    // 第一音節: 匹配長度 5 + 吞入 1 位分隔符 '\'' -> 終點爲 6，即邊 [0, 6)
    ASSERT_NE(graph.edges[0].find(6), graph.edges[0].end());
    EXPECT_NE(graph.edges[0][6].find(id_zfuro), graph.edges[0][6].end());

    // 第二音節: 承接頂點 6，終點爲 8，即邊 [6, 8)
    ASSERT_NE(graph.edges.find(6), graph.edges.end());
    ASSERT_NE(graph.edges[6].find(8), graph.edges[6].end());
    EXPECT_NE(graph.edges[6][8].find(id_sa), graph.edges[6][8].end());
  }

  // 情況 B: 無隔音符號連續連打 FZUROSA
  {
    SyllableGraph graph;
    int farthest =
        syllabifier.BuildSyllableGraph("FZUROSA", *loaded_prism_, &graph);
    EXPECT_EQ(7, farthest);

    // 第一音節邊: [0, 5)
    ASSERT_NE(graph.edges[0].find(5), graph.edges[0].end());
    EXPECT_NE(graph.edges[0][5].find(id_zfuro), graph.edges[0][5].end());

    // 第二音節邊: [5, 7)
    ASSERT_NE(graph.edges.find(5), graph.edges.end());
    ASSERT_NE(graph.edges[5].find(7), graph.edges[5].end());
    EXPECT_NE(graph.edges[5][7].find(id_sa), graph.edges[5][7].end());
  }
}

// 測試 4: 回退保證 (當 canonicalizer 爲 nullptr 時恢復原生前綴匹配)
TEST_F(CanonicalizeSyllabifierTest, NullCanonicalizerFallback) {
  // 不傳入 canonicalizer_，此時應走原生 CommonPrefixSearch
  Syllabifier syllabifier("'", false, false, nullptr);
  SyllableGraph graph;

  // 1. 輸入標準順序 ZFURO -> 必須成功
  int farthest_ordered =
      syllabifier.BuildSyllableGraph("ZFURO", *loaded_prism_, &graph);
  EXPECT_EQ(5, farthest_ordered);

  // 2. 輸入亂序 FZURO -> 未開重排時必須無法切分（或者長度無法推進到 5）
  SyllableGraph graph_disordered;
  int farthest_disordered = syllabifier.BuildSyllableGraph(
      "FZURO", *loaded_prism_, &graph_disordered);
  EXPECT_NE(5, farthest_disordered);
}
