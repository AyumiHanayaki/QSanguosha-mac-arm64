template <class T>
class QList {
public:
    QList();
    ~QList();
    int length() const;
    void append(const T &elem);
    void prepend(const T &elem);
    bool isEmpty() const;
    bool contains(const T &value) const;
    int removeAll(const T &value);
    bool removeOne(const T &value);
    QList<T> mid(int pos, int length = -1) const;
    int indexOf(const T &value, int from = 0);
};

// Bounds-checked like at(): Lua scripts call these on lists that can be
// empty, and QList's own first()/last()/removeAt()/replace() are undefined
// behaviour there (Q_ASSERT only in debug builds; release reads garbage).
%extend QList {
    T at(int i) const
    {
        return $self->value(i);
    }

    T first() const
    {
        return $self->value(0);
    }

    T last() const
    {
        return $self->value($self->length() - 1);
    }

    void removeAt(int i)
    {
        if (i >= 0 && i < $self->length())
            $self->removeAt(i);
    }

    void replace(int i, const T &value)
    {
        if (i >= 0 && i < $self->length())
            $self->replace(i, value);
    }

    // Qt 6 renamed QList::swap(int, int) to swapItemsAt; keep the Lua name.
    void swap(int i, int j)
    {
        $self->swapItemsAt(i, j);
    }
}

%template(SPlayerList) QList<ServerPlayer *>;
%template(PlayerList)  QList<const Player *>;
%template(CardList) QList<const Card *>;
%template(IntList) QList<int>;
%template(BoolList) QList<bool>;
%template(SkillList) QList<const Skill *>;
%template(DelayedTrickList) QList<const DelayedTrick *>;
%template(CardsMoveList) QList<CardsMoveStruct>;
%template(PlaceList) QList<Player::Place>;
%template(PhaseList) QList<Player::Phase>;
%template(GeneralList) QList<const General *>;